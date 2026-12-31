#pragma once
// Visit store: a flash journal for visit frames and the task that ships them.
//
// The journal follows the visit instead of copying it out afterwards. At
// begin_event an entry is opened; every step() programs whatever whole
// chunk of samples has accumulated in the buffer's RAM ring since (2 KB
// every ~100 s at 10 Hz, ~10 ms each on the original ESP32). That keeps
// the ring small: the analyzer reads older samples back from the entry
// through the mapping (samples_on_flash()). At end_event drain() writes
// the last partial chunk, the trailer is append()ed after it, and close()
// finishes the headers, so the frame is on flash before end_event returns
// and the buffer is free for the next visit with nothing to wait for.
// Flash bits only clear, so the header is written with an all-ones length
// at open and finished at close without an erase.
//
// Sectors ahead of the writer are blanked on quiet steps, so the writes
// that happen during a visit are programs only, never an erase.
//
// Nothing here blocks the loop task longer than one sector op, and the
// network never touches it: a shipper task publishes entries from a
// read-only mapping of the partition, and may block for as long as a bad
// link needs. The two share the pending table under a mutex.
//
// Visits go out oldest first. One that failed ASIDE_AFTER times is set aside,
// so that it can't hold back the others: it is passed over, and tried again
// ever more rarely, when nothing else can go. Only RAM knows, so a restart
// starts again with the oldest. It is never dropped for failing.
//
// Layout: entries start on sector boundaries, header then frame bytes.
//   u32 magic "LBJ1"  u32 seq  u32 len  u32 crc  u32 state  u32 kind  u32 pad[2]
//   state: FFFFFFFF writing -> 0000FFFF complete -> 00000000 delivered.
//   pad[0]: where in the frame a held visit's times go (visit_time.h); all
//   ones for a visit written with its time.
//   pad[1]: how far filling them in got. All ones: not yet, or cut off half
//   way through the first field. 0: done. Anything else, a half-written mark
//   too: the first field is complete and says what the second must be.
//   kind: what the entry holds; FFFFFFFF is a visit frame, so entries
//   written before the word existed read as visits. Other kinds (a
//   maintenance record, say) clear bits of it. Not covered by the crc.
//   len and crc (over magic, seq, len) are all-ones until close; the boot
//   scan only trusts an entry whose crc matches.
// Circular: an entry reserves up to MAX_ENTRY sectors ahead and evicts
// undelivered visits sector by sector only as it actually grows into them.
//
// ESP-IDF only — the replay harness never needs this.
#include <esp_log.h>
#include <esp_partition.h>
#include <esp_rom_crc.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>

#include "visit_time.h"

class VisitStore {
 public:
  static const uint32_t SECTOR = 4096;
  static const uint32_t MAX_ENTRY = 24;      // sectors a full frame spans: 36000 samples and ~26 KB of trailer room
  static const uint32_t ERASE_AHEAD = 8;     // kept blank in front of the writer
  static const uint32_t CHUNK = 2048;        // bytes programmed per step while a visit is open
  static const uint32_t MAGIC = 0x314A424C;  // "LBJ1" little-endian
  static const uint32_t HEADER = 32;
  static const int MAX_HELD = 64;            // visits whose time can still be worked out; more go out undated
  static const uint32_t ASIDE_AFTER = 3;     // failures, each in a round of its own
  static const uint32_t ROUND_S = 20;        // failures closer together count once; below the task's 30 s poll
  static const uint32_t RETRY_S = 300;       // until those set aside are tried again; doubles each time ...
  static const uint32_t RETRY_MAX_S = 3600;  // ... up to this
  // The MQTT client keeps a failed visit for 30 s and sends it again when it
  // reconnects, which can end the connection or use up the memory once more.
  static const uint32_t LEFTOVER_S = 35;

  enum : uint32_t { WRITING = 0xFFFFFFFFu, COMPLETE = 0x0000FFFFu, DELIVERED = 0u };
  enum : uint32_t { KIND_VISIT = 0xFFFFFFFFu };

  struct Header {
    uint32_t magic;
    uint32_t seq;
    uint32_t len;
    uint32_t crc;
    uint32_t state;
    uint32_t kind;
    uint32_t pad[2];
  };
  static_assert(sizeof(Header) == HEADER, "header layout");

  /** Publish `len` bytes; true once the client took them. Runs on the shipper task. */
  using PublishFn = std::function<bool(const char *data, size_t len)>;
  /**
   * Frame bytes the visit still holds in RAM: a pointer to offset `off` and
   * how many follow contiguously, or null once they are gone. Offsets start
   * after the frame's 8-byte header, which close() writes.
   */
  using FrameSource = std::function<const uint8_t *(uint32_t off, uint32_t *avail)>;

  bool setup(const char *label, PublishFn publish) {
    part_ = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, label);
    if (part_ == nullptr) {
      ESP_LOGE(TAG, "No '%s' partition", label);
      return false;
    }
    const void *mapped = nullptr;
    if (esp_partition_mmap(part_, 0, part_->size, ESP_PARTITION_MMAP_DATA, &mapped, &mmap_) != ESP_OK) {
      ESP_LOGE(TAG, "Cannot map '%s'", label);
      part_ = nullptr;  // as without a journal: step() would divide by no sectors
      return false;
    }
    map_ = static_cast<const uint8_t *>(mapped);
    nsec_ = part_->size / SECTOR;
    if (nsec_ < 3 * MAX_ENTRY) {
      ESP_LOGE(TAG, "'%s' too small: %u sectors", label, (unsigned) nsec_);
      part_ = nullptr;
      return false;
    }
    // Sized for the partition found; an entry takes at least a sector of it.
    blank_bits_.reset(new uint8_t[(nsec_ + 7) / 8]);
    pending_.reset(new Entry[nsec_]);
    publish_ = std::move(publish);
    lock_ = xSemaphoreCreateMutex();
    scan_();
    xTaskCreate(run_, "visit_ship", 5120, this, 1, &task_);
    ESP_LOGI(TAG, "%u KB journal, %d pending, head at sector %u", (unsigned) (nsec_ * SECTOR / 1024),
             pending_count_, (unsigned) head_);
    return true;
  }

  /**
   * Where the time comes from for visits closed with a HeldVisit, and how long
   * one waits for it. Before setup(). `clock` runs on the shipper task.
   */
  void set_clock(std::function<VisitClock()> clock, uint64_t give_up_ms) {
    clock_ = std::move(clock);
    give_up_ms_ = give_up_ms;
  }

  /**
   * Asked before each attempt; while it says no, nothing is tried and nothing
   * counts as a failure. Not set means always: being offline then counts as
   * failing. Before setup(). Runs on the shipper task.
   */
  void set_can_send(std::function<bool()> can_send) { can_send_ = std::move(can_send); }

  /**
   * Start an entry for the visit whose samples `src` hands out. Claims up to
   * MAX_ENTRY sectors ahead, so the shipper stays out of them, and writes
   * the header. One sector op at most.
   */
  bool open(FrameSource src) {
    if (part_ == nullptr || wr_.open) return false;
    if (head_ + MAX_ENTRY > nsec_) head_ = 0;
    xSemaphoreTake(lock_, portMAX_DELAY);
    // A wrap must not land on the entry the shipper is reading out.
    if (in_flight_.len && overlaps_(head_, MAX_ENTRY, in_flight_)) {
      head_ = (in_flight_.off + HEADER + in_flight_.len + SECTOR - 1) / SECTOR;
      if (head_ + MAX_ENTRY > nsec_) head_ = 0;
    }
    reserved_from_ = head_;
    reserved_count_ = MAX_ENTRY;
    xSemaphoreGive(lock_);

    wr_ = Write{std::move(src), head_, seq_next_++, 0, 0, true};
    prepare_sector_(head_);
    wr_.prepared = 1;
    Header h{MAGIC, wr_.seq, 0xFFFFFFFFu, 0xFFFFFFFFu, WRITING, KIND_VISIT, {0xFFFFFFFFu, 0xFFFFFFFFu}};
    set_blank_(head_, false);
    if (esp_partition_write(part_, head_ * SECTOR, &h, sizeof(h)) != ESP_OK) {
      abandon_("header write failed");
      return false;
    }
    wr_.written = 8;  // the frame's own header lands at close, once count is known
    return true;
  }

  bool is_open() const { return wr_.open; }

  /** The open visit's samples as written so far, through the mapping; null with no entry open. */
  const int16_t *samples_on_flash() const {
    return wr_.open ? reinterpret_cast<const int16_t *>(map_ + wr_.sector * SECTOR + HEADER + 8) : nullptr;
  }
  /** How many of those samples are on flash. */
  int samples_written() const { return wr_.open && wr_.written > 8 ? static_cast<int>((wr_.written - 8) / 2) : 0; }

  /**
   * Program whole chunks of the frame that have arrived since the last
   * call; `frame_bytes` is how much of the frame is final (8 + 2 * samples).
   * With no entry open, keeps the sectors ahead blank instead.
   */
  void step(uint32_t frame_bytes) {
    if (part_ == nullptr) return;
    if (wr_.open) {
      if (frame_bytes - wr_.written >= CHUNK)
        write_(CHUNK);
      else
        erase_ahead_(wr_.sector + wr_.prepared);  // quiet step: blank the sectors the visit will grow into
      return;
    }
    erase_ahead_(head_);
  }

  /** Write the frame out from the source up to byte `frame_bytes`, e.g. the visit's last samples. */
  bool drain(uint32_t frame_bytes) {
    while (wr_.open && wr_.written < frame_bytes) write_(frame_bytes - wr_.written);
    return wr_.open;
  }

  /** Add bytes after what is written so far (the trailer). */
  bool append(const char *data, size_t n) {
    if (!wr_.open) return false;
    program_(reinterpret_cast<const uint8_t *>(data), n);
    return wr_.open;
  }

  /**
   * The visit ended and everything is written: put the frame's own header
   * (`frame_header`, "LBV1" and the count) in front, then finish ours.
   * Synchronous, usually one sector op. `held`: its trailer was written with
   * BlobEnd::hold; it and the visits after it are sent once it has its time.
   */
  bool close(const uint8_t frame_header[8], const HeldVisit *held = nullptr) {
    if (!wr_.open) return false;
    uint32_t frame_len = wr_.written;
    uint32_t base = wr_.sector * SECTOR;
    esp_err_t err = esp_partition_write(part_, base + HEADER, frame_header, 8);
    Header h{MAGIC, wr_.seq, frame_len, 0, COMPLETE, KIND_VISIT, {0xFFFFFFFFu, 0xFFFFFFFFu}};
    h.crc = crc_(h);
    // Before the crc: an entry that counts as complete always names its gap.
    if (err == ESP_OK && held) err = esp_partition_write(part_, base + offsetof(Header, pad), &held->gap, 4);
    if (err == ESP_OK) err = esp_partition_write(part_, base + offsetof(Header, len), &h.len, 12);
    if (err != ESP_OK) {
      abandon_("close failed");
      return false;
    }
    Entry e{base, frame_len, wr_.seq, 0, 0};
    xSemaphoreTake(lock_, portMAX_DELAY);
    if (pending_count_ < (int) nsec_) pending_[pending_count_++] = e;
    if (held && held_count_ < MAX_HELD)
      held_[held_count_++] = Held{e.seq, held->duration_s, held->ended_up_ms, 0, Decision::NONE};
    reserved_count_ = 0;
    xSemaphoreGive(lock_);
    head_ = wr_.sector + sectors_(frame_len);
    if (head_ >= nsec_) head_ = 0;
    wr_.open = false;
    ESP_LOGI(TAG, "Journaled visit seq %u: %u bytes", (unsigned) e.seq, (unsigned) e.len);
    kick();
    return true;
  }

  /** Give up the open entry without recording it (the event was reset). */
  void discard() {
    if (wr_.open) abandon_("event reset");
  }

  /** Wake the shipper (on MQTT connect). */
  void kick() {
    if (task_) xTaskNotifyGive(task_);
  }

  int pending() const { return pending_count_; }

  /** Visits waiting for the clock whose time a restart would lose. */
  int held() const { return held_count_; }

  /** A visit is on its way to the broker. */
  bool sending() const { return in_flight_.len != 0; }

  /**
   * Settle what can be settled, then send until nothing is left, can_send says
   * no, or a visit fails that wasn't set aside before. Runs on the shipper task.
   */
  void ship() {
    // All of them, even with nothing to send to: a restart would lose their times.
    settle_held_();
    Entry e{};
    while ((!can_send_ || can_send_()) && next_to_ship_(&e)) {
      // With nobody to take the records, the journal only serves the analyzer.
      bool ok = !publish_ || publish_(reinterpret_cast<const char *>(map_ + e.off + HEADER), e.len);
      if (!ok) {
        failed_(e);
        if (e.fails >= ASIDE_AFTER) continue;
        return;
      }
      delivered_(e);
      retry_s_ = RETRY_S;
      if (publish_) ESP_LOGI(TAG, "Shipped visit seq %u (%u bytes)", (unsigned) e.seq, (unsigned) e.len);
    }
  }

  // Diagnostics.
  uint32_t sectors() const { return nsec_; }
  uint32_t head_sector() const { return head_; }
  uint32_t bytes_written() const { return wr_.open ? wr_.written : 0; }
  int blank_sectors() const {
    int c = 0;
    for (uint32_t i = 0; i < nsec_; i++) c += blank_(i) ? 1 : 0;
    return c;
  }

 private:
  static constexpr const char *TAG = "VS";

  struct Entry {
    uint32_t off;  // bytes from partition start
    uint32_t len;  // frame bytes after the header
    uint32_t seq;
    // RAM only, and gone with the entry, so the next visit in its sectors starts clean.
    uint32_t fails : 2;      // up to ASIDE_AFTER
    uint32_t failed_s : 30;  // up_s_() of the last one counted
  };

  enum class Decision : uint8_t { NONE, DATED, GIVEN_UP };
  /** What only this start knows of a held visit. An entry without one is given up. */
  struct Held {
    uint32_t seq;
    int32_t duration_s;
    uint64_t ended_up_ms;
    int64_t ended_s;    // once dated
    Decision decision;  // stands once made: writing it may already have begun
  };

  struct Write {
    FrameSource src;
    uint32_t sector;    // first sector of the entry
    uint32_t seq;
    uint32_t written;   // frame bytes on flash so far
    uint32_t prepared;  // sectors of the entry made ours so far
    bool open;
  };

  static uint32_t sectors_(uint32_t frame_len) { return (HEADER + frame_len + SECTOR - 1) / SECTOR; }
  static uint32_t crc_(const Header &h) { return esp_rom_crc32_le(0, reinterpret_cast<const uint8_t *>(&h), 12); }

  static bool overlaps_(uint32_t sector, uint32_t count, const Entry &e) {
    uint32_t a = sector * SECTOR, b = (sector + count) * SECTOR;
    return e.off < b && e.off + HEADER + e.len > a;
  }

  bool blank_(uint32_t s) const { return blank_bits_[s / 8] & (1u << (s % 8)); }
  void set_blank_(uint32_t s, bool v) {
    if (v)
      blank_bits_[s / 8] |= (1u << (s % 8));
    else
      blank_bits_[s / 8] &= ~(1u << (s % 8));
  }

  /** Whole-sector check against the mapping; boot only. */
  bool reads_blank_(uint32_t s) const {
    const uint32_t *p = reinterpret_cast<const uint32_t *>(map_ + s * SECTOR);
    for (uint32_t i = 0; i < SECTOR / 4; i++)
      if (p[i] != 0xFFFFFFFFu) return false;
    return true;
  }

  void scan_() {
    memset(blank_bits_.get(), 0, (nsec_ + 7) / 8);
    pending_count_ = 0;
    uint32_t max_seq = 0, after_max = 0;
    bool any = false;
    for (uint32_t s = 0; s < nsec_;) {
      const Header *h = reinterpret_cast<const Header *>(map_ + s * SECTOR);
      bool entry = h->magic == MAGIC && h->len != 0xFFFFFFFFu && h->crc == crc_(*h) &&
                   s + sectors_(h->len) <= nsec_;
      if (!entry) {
        set_blank_(s, reads_blank_(s));
        s++;
        continue;
      }
      if (h->state == COMPLETE && pending_count_ < (int) nsec_)
        pending_[pending_count_++] = Entry{s * SECTOR, h->len, h->seq, 0, 0};
      if (!any || h->seq > max_seq) {
        max_seq = h->seq;
        after_max = s + sectors_(h->len);
        any = true;
      }
      s += sectors_(h->len);
    }
    seq_next_ = any ? max_seq + 1 : 1;
    head_ = (any && after_max < nsec_) ? after_max : 0;
    sort_pending_();
  }

  void sort_pending_() {
    for (int i = 1; i < pending_count_; i++) {
      Entry e = pending_[i];
      int j = i - 1;
      while (j >= 0 && pending_[j].seq > e.seq) {
        pending_[j + 1] = pending_[j];
        j--;
      }
      pending_[j + 1] = e;
    }
  }

  int pending_at_(uint32_t sector, uint32_t count) const {
    for (int i = 0; i < pending_count_; i++)
      if (overlaps_(sector, count, pending_[i])) return i;
    return -1;
  }

  void remove_pending_(int i) {
    drop_held_(pending_[i].seq);
    for (int j = i; j + 1 < pending_count_; j++) pending_[j] = pending_[j + 1];
    pending_count_--;
  }

  void drop_held_(uint32_t seq) {
    for (int i = 0; i < held_count_; i++) {
      if (held_[i].seq != seq) continue;
      held_[i] = held_[--held_count_];
      return;
    }
  }

  bool unsettled_(const Entry &e) const {
    const Header *h = reinterpret_cast<const Header *>(map_ + e.off);
    return h->pad[0] != 0xFFFFFFFFu && h->pad[1] != 0 && e.len >= 2 * VISIT_TIME_FIELD &&
           h->pad[0] <= e.len - 2 * VISIT_TIME_FIELD;
  }

  /** Program inside a complete entry, unless the writer has dropped it meanwhile. */
  bool put_(const Entry &e, uint32_t off, const void *data, uint32_t n) {
    xSemaphoreTake(lock_, portMAX_DELAY);
    bool ok = false;
    for (int i = 0; i < pending_count_ && !ok; i++) ok = pending_[i].seq == e.seq;
    if (ok) ok = esp_partition_write(part_, e.off + off, data, n) == ESP_OK;
    xSemaphoreGive(lock_);
    return ok;
  }

  /** Fill in a held entry's times. Safe to repeat from any point it was cut off at. */
  bool settle_(const Entry &e, const Held &how) {
    const Header *h = reinterpret_cast<const Header *>(map_ + e.off);
    const uint32_t first = HEADER + h->pad[0], mark_at = offsetof(Header, pad) + 4;
    char field[VISIT_TIME_FIELD], spaces[VISIT_TIME_FIELD];
    memset(spaces, ' ', sizeof(spaces));
    if (h->pad[1] == 0xFFFFFFFFu) {
      const bool dated = how.decision == Decision::DATED;
      if (dated) visit_time_field(field, how.ended_s - how.duration_s, how.ended_s, true);
      const uint32_t mark = 0x0000FFFFu;
      if (!put_(e, first, dated ? field : spaces, sizeof(field)) || !put_(e, mark_at, &mark, 4)) return false;
    }
    const bool dated = map_[e.off + first] == 't';
    if (!dated) visit_time_field(field, 0, 0, false);
    const uint32_t done = 0;
    return put_(e, first + VISIT_TIME_FIELD, dated ? spaces : field, sizeof(field)) && put_(e, mark_at, &done, 4);
  }

  void settle_held_() {
    const VisitClock now = clock_ ? clock_() : VisitClock{false, 0, UINT64_MAX};
    uint32_t after = 0;
    for (;;) {
      Entry e{};
      Held how{0, 0, 0, 0, Decision::GIVEN_UP};
      xSemaphoreTake(lock_, portMAX_DELAY);
      for (int i = 0; i < pending_count_ && !e.len; i++)
        if (pending_[i].seq > after && unsettled_(pending_[i])) e = pending_[i];
      for (int i = 0; i < held_count_ && e.len; i++) {
        Held &row = held_[i];
        if (row.seq != e.seq) continue;
        if (row.ended_up_ms > now.up_ms) {
          // Ended after the clock was read above: next time.
        } else if (row.decision == Decision::NONE && now.valid) {
          row.ended_s = now.now_s - static_cast<int64_t>((now.up_ms - row.ended_up_ms) / 1000);
          row.decision = Decision::DATED;
        } else if (row.decision == Decision::NONE && now.up_ms - row.ended_up_ms >= give_up_ms_) {
          row.decision = Decision::GIVEN_UP;
        }
        how = row;
        break;
      }
      xSemaphoreGive(lock_);
      if (!e.len) return;
      after = e.seq;
      if (how.decision == Decision::NONE || !settle_(e, how)) continue;
      xSemaphoreTake(lock_, portMAX_DELAY);
      drop_held_(e.seq);
      xSemaphoreGive(lock_);
      ESP_LOGI(TAG, "Visit seq %u: %s", (unsigned) e.seq,
               how.decision == Decision::DATED ? "dated now the time is known" : "sent without a time");
    }
  }

  /** Make sector `s` ours: drop whatever undelivered visit sat there, blank it. */
  void prepare_sector_(uint32_t s) {
    xSemaphoreTake(lock_, portMAX_DELAY);
    for (int i; (i = pending_at_(s, 1)) >= 0;) {
      ESP_LOGW(TAG, "Journal full: dropping undelivered visit seq %u", (unsigned) pending_[i].seq);
      remove_pending_(i);
    }
    xSemaphoreGive(lock_);
    if (!blank_(s)) erase_(s);
  }

  void erase_(uint32_t s) {
    if (esp_partition_erase_range(part_, s * SECTOR, SECTOR) == ESP_OK) set_blank_(s, true);
  }

  /** Copy the next `n` frame bytes from the source, in as many pieces as the ring hands out. */
  void write_(uint32_t n) {
    while (wr_.open && n > 0) {
      uint32_t avail = 0;
      const uint8_t *p = wr_.src ? wr_.src(wr_.written, &avail) : nullptr;
      if (p == nullptr || avail == 0) {
        abandon_("samples left RAM before they were written");
        return;
      }
      uint32_t k = std::min(n, avail);
      program_(p, k);
      n -= k;
    }
  }

  /** Program `n` bytes at the end of the entry; sectors are prepared as it grows into them. */
  void program_(const uint8_t *data, uint32_t n) {
    if (n == 0) return;
    if (HEADER + wr_.written + n > MAX_ENTRY * SECTOR) {
      abandon_("visit larger than an entry");
      return;
    }
    uint32_t off = wr_.sector * SECTOR + HEADER + wr_.written;
    uint32_t last = (off + n - 1) / SECTOR;
    for (uint32_t s = wr_.sector + wr_.prepared; s <= last; s++) {
      prepare_sector_(s);
      wr_.prepared = s - wr_.sector + 1;
    }
    for (uint32_t s = wr_.sector; s <= last; s++) set_blank_(s, false);
    if (esp_partition_write(part_, off, data, n) != ESP_OK) {
      abandon_("write failed");
      return;
    }
    wr_.written += n;
  }

  void abandon_(const char *why) {
    ESP_LOGE(TAG, "Visit seq %u lost: %s", (unsigned) wr_.seq, why);
    xSemaphoreTake(lock_, portMAX_DELAY);
    reserved_count_ = 0;
    xSemaphoreGive(lock_);
    head_ = wr_.sector + (wr_.prepared ? wr_.prepared : 1);
    if (head_ >= nsec_) head_ = 0;
    wr_.open = false;
  }

  /** Keep the sectors in front of `from` blank, never into undelivered visits. One erase at most. */
  void erase_ahead_(uint32_t from) {
    for (uint32_t j = 0; j < ERASE_AHEAD; j++) {
      uint32_t s = (from + j) % nsec_;
      if (blank_(s)) continue;
      xSemaphoreTake(lock_, portMAX_DELAY);
      bool taken = pending_at_(s, 1) >= 0 || (in_flight_.len && overlaps_(s, 1, in_flight_));
      xSemaphoreGive(lock_);
      if (taken) return;
      erase_(s);
      return;
    }
  }

  /** Seconds this start has run, on the clock held visits go by. */
  uint32_t up_s_() const {
    return static_cast<uint32_t>((clock_ ? clock_().up_ms : static_cast<uint64_t>(esp_timer_get_time() / 1000)) / 1000);
  }

  /**
   * Oldest pending entry the writer is not about to grow into; becomes in-flight.
   * None past one still held. With only visits set aside left, they go in
   * passes, oldest first and each tried once a pass, so that one that never
   * goes can't use up the others' turns.
   */
  bool next_to_ship_(Entry *out) {
    const uint32_t now = up_s_(), since = now - last_failed_s_;
    int next = -1, first_aside = -1, untried = -1;
    xSemaphoreTake(lock_, portMAX_DELAY);
    for (int i = 0; i < pending_count_; i++) {
      const Entry &e = pending_[i];
      if (reserved_count_ && overlaps_(reserved_from_, reserved_count_, e)) continue;
      if (unsettled_(e)) break;
      if (e.fails < ASIDE_AFTER) {
        next = i;
        break;
      }
      if (first_aside < 0) first_aside = i;
      if (untried < 0 && e.failed_s < pass_from_s_) untried = i;
    }
    if (next < 0 && untried >= 0) {
      if (since >= LEFTOVER_S) next = untried;
    } else if (next < 0 && first_aside >= 0 && since >= retry_s_) {
      pass_from_s_ = now;
      retry_s_ = std::min(2 * retry_s_, uint32_t{RETRY_MAX_S});
      next = first_aside;
    }
    if (next >= 0) *out = in_flight_ = pending_[next];
    xSemaphoreGive(lock_);
    return next >= 0;
  }

  /** `e` was not taken: count it against the visit, unless the writer has dropped it meanwhile. */
  void failed_(const Entry &e) {
    const uint32_t now = up_s_();
    bool aside = false;
    last_failed_s_ = now;
    xSemaphoreTake(lock_, portMAX_DELAY);
    in_flight_ = Entry{};
    for (int i = 0; i < pending_count_; i++) {
      Entry &p = pending_[i];
      if (p.seq != e.seq) continue;
      if (p.fails >= ASIDE_AFTER) {
        p.failed_s = now;
      } else if (p.fails == 0 || now - p.failed_s >= ROUND_S) {
        p.failed_s = now;
        aside = ++p.fails == ASIDE_AFTER;
      }
      break;
    }
    xSemaphoreGive(lock_);
    if (!aside) return;
    retry_s_ = RETRY_S;
    ESP_LOGW(TAG, "Visit seq %u not taken: the others go first", (unsigned) e.seq);
  }

  /** Delivered: drop it from the table and clear its state word, unless the sector moved on. */
  void delivered_(const Entry &e) {
    xSemaphoreTake(lock_, portMAX_DELAY);
    in_flight_ = Entry{};
    for (int i = 0; i < pending_count_; i++) {
      if (pending_[i].off == e.off && pending_[i].seq == e.seq) {
        remove_pending_(i);
        break;
      }
    }
    const Header *h = reinterpret_cast<const Header *>(map_ + e.off);
    if (h->magic == MAGIC && h->seq == e.seq) {
      uint32_t zero = DELIVERED;
      esp_partition_write(part_, e.off + offsetof(Header, state), &zero, 4);
    }
    xSemaphoreGive(lock_);
  }

  static void run_(void *arg) {
    auto *self = static_cast<VisitStore *>(arg);
    for (;;) {
      // Kicked on close and on MQTT connect; the poll covers a publish that
      // failed for a reason nobody signals, and entries a close just freed.
      ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(30000));
      self->ship();
    }
  }

  const esp_partition_t *part_ = nullptr;
  esp_partition_mmap_handle_t mmap_ = 0;
  const uint8_t *map_ = nullptr;
  uint32_t nsec_ = 0;
  uint32_t head_ = 0;
  uint32_t seq_next_ = 1;
  std::unique_ptr<uint8_t[]> blank_bits_;  // sectors known to read all-FF
  std::unique_ptr<Entry[]> pending_;
  int pending_count_ = 0;
  Held held_[MAX_HELD];
  int held_count_ = 0;
  std::function<VisitClock()> clock_;
  uint64_t give_up_ms_ = 0;
  std::function<bool()> can_send_;
  // Shipper task only, on up_s_():
  uint32_t last_failed_s_ = 0;   // any visit's last failed try
  uint32_t pass_from_s_ = 0;     // when the last pass over those set aside began
  uint32_t retry_s_ = RETRY_S;   // from the last failed try to the next pass
  Write wr_{};
  PublishFn publish_;
  SemaphoreHandle_t lock_ = nullptr;
  TaskHandle_t task_ = nullptr;
  Entry in_flight_{};           // what the shipper is publishing; its sectors are off limits
  uint32_t reserved_from_ = 0;  // window the open entry may grow into; the shipper stays out
  uint32_t reserved_count_ = 0;
};

inline VisitStore &get_visit_store() {
  static VisitStore instance;
  return instance;
}
