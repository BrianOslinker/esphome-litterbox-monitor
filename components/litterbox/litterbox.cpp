#include "litterbox.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#include "esphome/core/application.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

#ifndef ESPHOME_PROJECT_NAME
#define ESPHOME_PROJECT_NAME "CristianChelu.LitterboxMonitor"
#define ESPHOME_PROJECT_VERSION "component"
#endif

namespace esphome::litterbox {

static const char *const TAG = "litterbox";

static constexpr uint32_t CALIBRATION_STEP_MS = 15 * 1000;
/** A visit without a time waits this long for the clock (visit_time.h). */
static constexpr uint64_t HOLD_AT_MOST_MS = 24ULL * 3600 * 1000;
static uint64_t up_ms() { return static_cast<uint64_t>(esp_timer_get_time() / 1000); }
static constexpr uint32_t CALIBRATION_ZERO_MS = 15 * 60 * 1000;
// An event that ends this far below its start, with nothing to explain it, isn't trusted.
static constexpr float LOW_END_KG = 0.3f;

// ---------------------------------------------------------------------------
// Settings and buttons

void Setting::setup() {
  float value;
  this->pref_ = this->make_entity_preference<float>();
  if (!this->pref_.load(&value)) value = this->first_;
  this->publish_state(value);
}

void Setting::control(float value) {
  this->publish_state(value);
  this->pref_.save(&value);
}

void ActionButton::press_action() {
  switch (this->action_) {
    case ButtonAction::RESET_CLEAN: return this->box_->reset_clean();
    case ButtonAction::RESET_DEEP_CLEAN: return this->box_->reset_deep_clean();
    case ButtonAction::CALIBRATE: return this->box_->calibrate_next();
    case ButtonAction::MEASURE_NOISE: return this->box_->measure_noise();
    case ButtonAction::WEIGH_EMPTY_BOX: return this->box_->weigh_empty_box();
    case ButtonAction::TAKE_AS_FULL: return this->box_->take_as_full();
  }
}

// ---------------------------------------------------------------------------
// Life cycle

void Litterbox::setup() {
  this->cat_weights_.load();
  this->daily_visits_.load();
  this->daily_pees_.load();
  this->daily_poops_.load();
  this->daily_day_.load();
  this->wobble_level_.load();
  this->wobble_clean_run_.load();
  this->litter_changed_.load();
  this->tare_.load();
  this->auto_tare_.load();
  this->found_.load();
  this->calibrated_at_.load();
  this->calibration_tare_.load();
  this->calibration_coefficient_.load();
  this->measured_box_g_.load();
  this->zero_drift_g_.load();
  this->auto_box_weight_.load();
  this->auto_full_litter_.load();
  this->load_cats_();

  this->vibrating_.set_delays(0, this->vibration_off_delay_ * 1000);
  this->cat_on_.set_delays(2000, 0);
  this->active_.set_delays(0, this->activity_off_delay_ * 1000);

  this->configure_box_();
  for (Setting *setting : {this->empty_box_weight_, this->still_limit_, this->lid_weight_})
    setting->add_on_state_callback([this](float) { this->configure_box_(); });
  this->watch_.set_limit(this->scale_silent_after_ * 1000);
  this->scale_problem_->publish_state(false);
  this->calibration_step_->publish_state("Ready to tare");
  // A new box has nothing to compare what is on it with.
  if (this->tare_.value != 0) this->early_.start(millis());

  // No event is open, so the analyzer is at "empty" by definition.
  this->state_machine_->publish_state("empty");
  this->occupancy_->publish_state(false);
  this->base_stability_->publish_state(this->wobble_level_.value >= WobbleMeter::FULL);
  this->publish_cats_();
  if (!std::isnan(this->measured_box_g_.value)) this->measured_box_weight_->publish_state(this->measured_box_g_.value);
  if (!std::isnan(this->zero_drift_g_.value)) this->zero_drift_->publish_state(this->zero_drift_g_.value);
  this->load_totals_();
  this->load_last_visit_();
  this->publish_minutely_();

  // The journal's own task is the only thing that ever hands out a record.
  VisitStore &store = get_visit_store();
  store.set_clock(
      [this]() {
        const auto now = this->clock_->now();
        return VisitClock{now.is_valid(), now.timestamp, up_ms()};
      },
      HOLD_AT_MOST_MS);
  store.set_can_send(this->visit_sink_ready_);
  store.setup("visits", this->visit_sink_);

  this->clock_->add_on_time_sync_callback([this]() {
    // Catch up on a midnight missed while powered off or without a clock.
    this->roll_daily_counters_();
    this->date_last_visit_();
    // The countdown is unknown until the clock is valid; don't wait a minute more.
    this->publish_minutely_();
  });
  this->scale_->add_on_state_callback([this](float counts) { this->on_counts_(counts); });

  // The journal keeps pace with the visit: whole 2 KB chunks of samples go to
  // flash as they fill (every ~100 s), so end_event_ has almost nothing left to
  // write, and the buffer learns how far back it can read from flash instead
  // of RAM. Between visits the sectors ahead are kept blank.
  this->set_interval("journal", 20, []() {
    VisitStore &store = get_visit_store();
    WeightBuffer &buf = get_weight_buf();
    store.step(8 + 2 * buf.count());
    buf.set_backing(store.samples_on_flash(), store.samples_written());
  });
  this->set_interval("second", 1000, [this]() {
    this->roll_daily_counters_();
    this->save_();
  });
  this->set_interval("minute", 60000, [this]() { this->publish_minutely_(); });
}

void Litterbox::loop() {
  const uint32_t now = millis();
  this->vibration_edge_(this->vibrating_.poll(now));
  this->cat_on_.poll(now);
  if (this->cat_on_.known()) this->cat_event_->publish_state(this->cat_on_.on());

  // The quiet that has run out comes first: movement in the same instant is
  // the next event, not more of this one.
  this->activity_edge_(this->active_.poll(now));
  this->activity_edge_(this->active_.set(this->cat_on_.on() || this->vibrating_.on() || this->occupied_, now));
  this->watch_scale_();
  this->catch_early_cat_();
  this->poll_setup_();
  this->poll_reset_clean_();
  this->poll_weigh_empty_box_();

  this->poll_calibration_();

  if (this->cats_wanted_ && !this->open_) this->apply_cats_();
  // A few seconds late, so that several cats in a row take one restart. Not
  // between the two steps of a calibration: the first would be lost, and the
  // second taken for it.
  if (this->restart_wanted_ && !this->open_ && !this->calibration_tared() && this->step_ == Step::NONE &&
      now - this->restart_wanted_ms_ >= 3000)
    this->restart_();
}

bool Litterbox::in_use() const {
  // Activity counts by itself: a cat that is in when the box starts opens no
  // event. Unknown for the first few seconds, until the scale has been looked at.
  return this->open_ || this->hold_.on || !this->active_.known() || this->active_.on() || this->step_ != Step::NONE ||
         this->calibration_tared() || this->cats_wanted_ || this->restart_wanted_;
}

void Litterbox::dump_config() {
  ESP_LOGCONFIG(TAG, "Litter box: calibration %.2f counts/kg, zero at %.0f counts",
                this->calibration_coefficient_.value, this->calibration_tare_.value);
  for (size_t i = 0; i < MAX_CATS; i++)
    if (*this->cat_name(i)) {
      ESP_LOGCONFIG(TAG, "  Cat %u: %s, %.2f kg", (unsigned) i + 1, this->cat_name(i), this->cat_weight(i));
    }
}

void Litterbox::save_() {
  // Before the tare: a new tare with the old waste would look like nothing
  // happened. ESPHome writes in the order things were first saved since its last
  // write, so whatever moves the tare must also write_() at once.
  if (!this->totals_.value.in_doubt)
    this->totals_.value = {this->waste_g_, this->visits_, this->litter_kg_};
  this->last_visit_.save();
  this->totals_.save();
  this->cat_names_.save();
  this->cat_weights_.save();
  this->daily_visits_.save();
  this->daily_pees_.save();
  this->daily_poops_.save();
  this->daily_day_.save();
  this->wobble_level_.save();
  this->wobble_clean_run_.save();
  this->measured_box_g_.save();
  this->zero_drift_g_.save();
  this->litter_changed_.save();
  this->tare_.save();
  this->auto_tare_.save();
  this->found_.save();
  this->calibrated_at_.save();
  this->calibration_tare_.save();
  this->calibration_coefficient_.save();
}

/** With the box off the board, what comes back may be another filling: as after a power cut. */
void Litterbox::on_shutdown() {
  this->save_();
  if (!get_box_monitor().absent()) return;
  this->totals_.value.in_doubt = 1;
  this->totals_.save();
}

/** Into flash now: a crash loses what waits there for ESPHome's next write, up to a minute. */
void Litterbox::write_() {
  global_preferences->sync();  // what was waiting would go first, see save_
  this->save_();
  global_preferences->sync();
}

// ---------------------------------------------------------------------------
// One reading

void Litterbox::on_counts_(float counts) {
  if (this->step_ != Step::NONE) {
    this->averaged_.add(counts);
    bool zero_spoilt;
    this->try_calibration_step_(zero_spoilt);
  }
  // Whatever ran out before this reading did so without it.
  this->vibration_edge_(this->vibrating_.poll(millis()));
  this->cat_on_.poll(millis());
  const float kg = (counts - this->calibration_tare_.value) / this->calibration_coefficient_.value;
  if (!(kg <= 40.0f && kg >= -20.0f)) return;
  const bool spike = !(fabsf(kg - this->last_kg_) < this->spike_threshold_);
  this->last_kg_ = kg;
  if (spike) return;
  this->watch_.reading(counts, millis());

  this->track_box_(kg);
  if (this->open_) this->record_(kg);
  // The 10 Hz stream only while something is going on.
  if (this->active_.on())
    this->unfiltered_weight_->publish_state(kg - this->tare_.value - this->auto_tare_.value);

  this->window_[this->window_at_] = kg;
  this->window_at_ = (this->window_at_ + 1) % this->window_.size();
  if (this->window_count_ < this->window_.size()) this->window_count_++;
  std::array<float, 5> sorted = this->window_;
  std::sort(sorted.begin(), sorted.begin() + this->window_count_);
  this->on_level_(sorted[static_cast<size_t>(ceilf(this->window_count_ * 0.9f)) - 1]);
}

/** On the absolute weight, at all times: is the box on the board at all? */
void Litterbox::track_box_(float kg) {
  BoxMonitor &monitor = get_box_monitor();
  // The median of the last three: one wrong reading would otherwise start the
  // stillness count over.
  const float g = kg * 1000.0f;
  const float was1 = this->last_g_[0], was2 = this->last_g_[1];
  const float median = std::isnan(was2) ? g : std::max(std::min(g, was1), std::min(std::max(g, was1), was2));
  this->last_g_ = {g, was1};
  monitor.process(median, g);
  if (monitor.noise_probe_running() && this->vibrating_.on()) {
    monitor.cancel_noise_probe();
    this->scale_noise_test_->publish_state("Moved – press to retry");
  }
  if (monitor.take_noise_probe_result()) {
    const float least_g = monitor.noise_probe_min_limit_g();
    this->scale_noise_->publish_state(monitor.noise_probe_median_g());
    this->min_still_limit_->publish_state(least_g);
    this->scale_noise_test_->publish_state(least_g > 3.0f ? "Too noisy – check wiring" : "Done");
  }
  // Once at startup as well as on change, but not before the window is full: a
  // second of unknown beats a second of a normal that may be wrong.
  if (!monitor.ready() || (this->box_shown_ && monitor.state() == this->shown_box_)) return;
  this->box_state_->publish_state(box_state_str(monitor.state()));
  this->shown_box_ = monitor.state();
  this->box_shown_ = true;
}

void Litterbox::record_(float kg) {
  const float tared_g = (kg - this->tare_.value - this->auto_tare_.value) * 1000.0f;
  // The buffer is the record of the visit, so the state machine runs on what
  // the buffer holds (1 g, or 0.1 g while occupied), not on the raw float.
  // Replaying the buffer then reproduces it.
  get_visit_recorder().sample(this->samples_, millis());
  const float seen_g = get_weight_buf().push(tared_g);
  get_analyzer().process_sample(seen_g, this->samples_);
  const AnalyzerState state = get_analyzer().current_state();
  if (state != this->shown_state_) {
    this->state_machine_->publish_state(analyzer_state_str(state));
    this->shown_state_ = state;
  }
  this->samples_++;

  // Fresh litter sitting dead still doesn't need to wait out the timeout, which
  // only runs because the added mass keeps the box occupied.
  BoxMonitor &monitor = get_box_monitor();
  if (monitor.take_lid_back()) {
    this->end_held_ = false;
    this->end_event_();
  } else if (this->end_held_ && !monitor.holding()) {
    // The lid stayed off too long to wait for.
    this->end_held_ = false;
    if (!this->active_.on()) this->end_event_();
  } else if (!this->end_held_ && monitor.settled()) {
    this->end_event_();
  }
}

/** `kg` is the steadier weight: the 0.9 quantile of the last five. */
void Litterbox::on_level_(float kg) {
  this->raw_kg_ = kg;
  this->raw_weight_->publish_state(kg);
  const float tared = kg - this->tare_.value - this->auto_tare_.value;
  this->tared_kg_ = fabsf(tared) < 0.001f ? 0.0f : tared;
  this->tared_weight_->publish_state(this->tared_kg_);

  this->occupied_ = this->tared_kg_ >= (this->occupied_ ? 0.6f : 0.9f);
  this->occupancy_->publish_state(this->occupied_);
  if (this->occupied_ && !this->weighed_ && !this->in_at_start_) {
    this->in_at_start_ = true;
    this->missed_visit_();
    this->write_();  // another start before it is weighed has to know too
  }
  bool known_cat = false;
  for (float cat : this->cat_weights_.value)
    known_cat |= cat != 0.0f && fabsf(this->tared_kg_ - cat) / cat < match_tolerance();
  this->set_cat_detected_(known_cat);

  // Follow the idle scale: temperature, drying litter.
  if (fabsf(this->tared_kg_) < 0.005f && !this->active_.on()) {
    this->auto_tare_.value += this->tared_kg_;
    if (this->weighed_) this->found_.value = 0;  // before that, judge_totals_ needs it
  }

  this->vibration_edge_(this->vibrating_.set(!(fabsf(kg - this->last_raw_kg_) < this->vibration_threshold_), millis()));
  this->last_raw_kg_ = kg;
}

void Litterbox::vibration_edge_(Edge edge) {
  if (this->vibrating_.known()) this->vibration_->publish_state(this->vibrating_.on());
  if (edge == Edge::ON) this->cancel_timeout("event_timeout");
  if (edge == Edge::OFF) this->start_event_timeout_();
}

void Litterbox::start_event_timeout_() {
  this->set_timeout("event_timeout", this->event_timeout_ * 1000, [this]() {
    ESP_LOGI(TAG, "Event timeout after %d s of inactivity", this->event_timeout_);
    this->end_event_();
  });
}

void Litterbox::activity_edge_(Edge edge) {
  if (this->active_.known()) this->activity_->publish_state(this->active_.on());
  if (edge == Edge::ON) this->begin_event_();
  if (edge == Edge::OFF) this->end_event_();
}

void Litterbox::set_cat_detected_(bool on) {
  this->cat_on_.set(on, millis());
  if (this->cat_on_.known()) this->cat_event_->publish_state(this->cat_on_.on());
}

/** Only once calibrated: before that the box says so itself. */
void Litterbox::watch_scale_() {
  const bool problem = this->watch_.check(millis()) && this->calibration().valid();
  if (problem == this->problem_) return;
  this->problem_ = problem;
  this->scale_problem_->publish_state(problem);
  if (problem) {
    ESP_LOGE(TAG, "No usable reading for %d s: check the scale's wiring", this->scale_silent_after_);
    // It would keep its last state, and with it the activity.
    this->vibration_edge_(this->vibrating_.stop());
    if (this->open_) this->end_event_();
  } else {
    // A level that moved in the silence sets off nothing by itself, so an event
    // of its own brings the tare up to date.
    ESP_LOGW(TAG, "Readings are back");
    this->begin_partly_seen_();
  }
}

/**
 * Activity that is on when the box starts is no change, so it opens no event. A
 * cat in then would leave no record and a stale tare.
 */
void Litterbox::catch_early_cat_() {
  if (!this->early_.running(millis()) || !this->occupied_ || !this->active_.on()) return;
  this->early_.stop();
  this->begin_partly_seen_();
}

/** An event whose start nobody saw. */
void Litterbox::begin_partly_seen_() {
  if (this->open_) return;
  this->begin_event_();
  this->partly_seen_ = this->open_;
}

// ---------------------------------------------------------------------------
// The event

/** Activity just began, or the last event closed while the scale was still busy. */
void Litterbox::begin_event_() {
  if (this->open_ || this->hold_.on || this->watch_.silent()) return;
  this->open_ = true;
  this->partly_seen_ = false;
  this->opened_ms_ = millis();
  this->samples_ = 0;
  WeightBuffer &buf = get_weight_buf();
  get_analyzer().init(this->cat_weights_.value.data(), SA_MAX_CATS);
  // An empty name would be the first free slot.
  const int rule_cat = this->duration_rule_cat_.empty() ? -1 : this->find_cat_(this->duration_rule_cat_);
  get_analyzer().set_duration_rule(rule_cat, this->duration_rule_pee_max_,
                                   this->duration_rule_min_still_, this->duration_rule_min_still_low_);
  buf.reset();
  get_analyzer().attach_buffer(&buf);
  get_visit_recorder().begin(this->opened_ms_);
  // The journal entry this visit is written into as it happens, straight out
  // of the buffer's ring.
  if (!get_visit_store().open([](uint32_t off, uint32_t *avail) { return get_weight_buf().frame_bytes(off, avail); }))
    ESP_LOGW(TAG, "No journal entry: a visit longer than %d s will not be analysed", SA_RING / 10);
  get_box_monitor().begin_event((this->tare_.value + this->auto_tare_.value) * 1000.0f);
  // Otherwise it starts when the vibration stops.
  if (!this->vibrating_.on()) this->start_event_timeout_();
}

/**
 * Score the visit, work out what happened to the box, then tare. Runs when
 * activity drops, on the inactivity timeout, and when fresh litter has settled.
 * Order matters: everything is judged against the old tare, and the tare moves
 * last, if at all.
 */
void Litterbox::end_event_() {
  const bool silent = this->watch_.silent();
  if (!silent && !this->hold_.on) this->judge_totals_();
  this->cancel_timeout("event_timeout");
  BoxMonitor &monitor = get_box_monitor();
  // The lid is off: whatever is going on isn't over.
  this->end_held_ = this->open_ && !silent && monitor.holding();
  if (this->end_held_) return;
  if (this->open_) {
    this->open_ = false;
    const uint32_t ms = millis();
    const auto now = this->clock_->now();
    const int duration = (ms - this->opened_ms_) / 1000;
    const bool long_enough = duration >= 10 && this->samples_ >= 100;
    // Where the scale sits now, relative to the start of the event.
    float end_kg = this->tared_kg_;
    // A cat was already scored in the event this one continues.
    const bool continued = this->continues_;
    const BlobConfig cfg = this->blob_config_();

    const StateResult *visit = this->analyze_(duration, this->samples_, long_enough, get_weight_buf().complete());
    // "Nothing" isn't known of what nobody saw.
    if (visit != nullptr && (silent || this->partly_seen_)) get_analyzer().doubt_no_elimination();
    bool cat_event = visit != nullptr && visit->detected_cat >= 0;
    // What was put on or taken off before the cat got in is not the cat's.
    const float pre_g = cat_event ? get_analyzer().pre_entry_g() : 0.0f;
    end_kg -= pre_g / 1000.0f;
    this->state_machine_->publish_state("empty");
    this->shown_state_ = AnalyzerState::EMPTY;

    // Judged on the absolute level. A continued event is a cat leaving, never a scoop.
    BoxEvent box = monitor.finalize(duration, cat_event || continued);
    if (silent) box.kind = BoxEventKind::NONE;
    // Lighter than before a part nobody saw is no proof of a scoop.
    if (this->partly_seen_ && box.kind == BoxEventKind::SCOOP && !box.handled) box.kind = BoxEventKind::NONE;
    // The lid's own weight isn't the cat's either, unless pre_g has it already.
    const bool lid_before_cat =
        pre_g * box.lid_delta_g > 0 && fabsf(pre_g) >= fabsf(box.lid_delta_g) - this->lid_tolerance_;
    if (!lid_before_cat) end_kg -= box.lid_delta_g / 1000.0f;

    const float old_zero_kg = this->tare_.value + this->auto_tare_.value;
    const bool held_low = this->low_hold_.held(ms);
    const float sunk_kg = held_low ? this->low_hold_.sunk_kg(old_zero_kg) : 0.0f;
    const bool low_end = box.kind == BoxEventKind::NONE && !box.absent && box.lid_delta_g == 0 &&
                         end_kg < -LOW_END_KG && (cat_event || continued || held_low);
    const bool recovered =
        held_low && !box.absent && sunk_kg > LOW_END_KG && fabsf(this->tared_kg_ - sunk_kg) < LOW_END_KG;
    // What it was, once the undo rules have had their say. The record keeps box.kind.
    BoxEventKind kind = box.kind;
    if (recovered && kind == BoxEventKind::TOP_UP && box.litter_added_g < sunk_kg * 1000.0f + this->min_top_up_weight_)
      kind = BoxEventKind::NONE;

    const float taken_g = -end_kg * 1000.0f;
    const bool can_come_off = (kind == BoxEventKind::NONE || kind == BoxEventKind::SCOOP) && !box.absent && !silent &&
                              !cat_event && !continued && !held_low && (!this->partly_seen_ || box.handled);
    const bool refill_off = this->refill_.active(ms) && can_come_off && this->refill_.came_off(taken_g);
    const bool refill_undone = refill_off && this->refill_.only_that(taken_g);
    if (refill_undone) kind = box.kind = BoxEventKind::NONE;
    const bool maintenance =
        kind == BoxEventKind::SCOOP || kind == BoxEventKind::TOP_UP || kind == BoxEventKind::DEEP_CLEAN;
    const bool not_counted = this->setup_doubt_ && !silent && maintenance;
    if (not_counted) {
      ESP_LOGI(TAG, "%s not counted: it may be the known weight of the setup", box_event_str(kind));
      kind = box.kind = BoxEventKind::NONE;
      // As for one that counts: it outranks a cat that weighs the same.
      visit = nullptr;
      cat_event = false;
    }
    if (recovered) end_kg -= sunk_kg;

    const bool late = continued && cat_event && this->uncounted_s_ > 0;
    const bool first = !continued || late;
    const int visit_s = duration + (late ? this->uncounted_s_ : 0);

    const float zero_g = box.zero_valid ? box.zero_error_g : 0.0f;
    const float zero_kg = zero_g / 1000.0f;
    const float level_kg = (box.level_g - zero_g) / 1000.0f;
    ESP_LOGI(TAG, "Event: %s level=%.0fg added=%.0fg box=%.0fg zero=%.0fg%s absent=%d%s%s%s%s", box_event_str(kind),
             box.level_g, box.litter_added_g, box.box_measured_g, zero_g, box.zero_valid ? "" : " (unchecked)",
             (int) box.absent, low_end ? " low end" : "", recovered ? " recovered" : "", silent ? " silent" : "",
             this->partly_seen_ ? " partly seen" : "");
    this->still_stretch_->publish_state(box.longest_still_s);

    // Maintenance outranks the visit: a bag that happens to weigh what a cat
    // does matches the cat by weight, but it went inert, and that is the
    // stronger evidence.
    if (visit != nullptr && kind == BoxEventKind::NONE && !silent)
      this->score_visit_(*visit, visit_s, first, continued, low_end, cfg);
    else if (cat_event)
      ESP_LOGI(TAG, "Cat match dropped: the event was a %s", silent ? "silence" : box_event_str(kind));
    this->score_box_(box, kind, level_kg, zero_g);
    this->undo_raises_(box, kind, level_kg, taken_g, can_come_off, refill_off, refill_undone);
    const bool cat_inside = kind == BoxEventKind::NONE && long_enough && !box.absent && !silent &&
                            this->score_waste_(cat_event, first, continued, low_end, end_kg) && !not_counted;
    // Only a cat ends the doubt, and not while the tare is held: that may be the weight's.
    if (cat_event && !box.absent && !cat_inside && !silent) this->setup_doubt_ = false;

    // Not any event that isn't maintenance: a scoop too short to be seen as one
    // is what a late scoop is reported for. Without a verdict it may have been a cat.
    // As much as a cat gone again is one the box didn't know, tared after two timeouts.
    const bool one_left = !box.absent && end_kg < -this->heavy_kg_();
    if (kind == BoxEventKind::NONE && !not_counted &&
        (one_left || (long_enough && (cat_event || continued || visit == nullptr || end_kg > 0.005f)))) {
      this->last_visit_.value.at = UNDATED;
      this->visit_ms_ = ms;
      if (first && !low_end && !silent) {  // else only the same cat leaving
        VisitSummary summary{.at = UNDATED, .duration_s = visit_s};
        if (cat_event) summary.cat = this->cat_names_.value[visit->detected_cat];
        summary.type = elimination_type_str(visit ? visit->elimination_type : EliminationType::UNKNOWN);
        this->visit_summary_ = summary;
        this->summary_visit_ms_ = this->visit_ms_;
      }
      this->date_last_visit_();
    }
    if (kind != BoxEventKind::NONE) {
      const bool added = kind == BoxEventKind::TOP_UP || kind == BoxEventKind::DEEP_CLEAN;
      this->maintenance_summary_ = {UNDATED, box_event_str(kind), added ? box.litter_added_g : NAN};
      this->summary_maintenance_ms_ = ms;
      this->date_last_visit_();
    }

    // The bare board is the reference the calibration was taken on. Whatever it
    // reads now is drift; fold it into the calibration so absolute readings
    // stay honest across seasons.
    if (box.zero_valid) {
      this->calibration_tare_.value += zero_kg * this->calibration_coefficient_.value;
      this->zero_drift_g_.value = zero_g;
      this->zero_drift_->publish_state(zero_g);
    }
    if (box.absent || silent) {
      // Whatever comes back is judged against the level before the lift, so a
      // scoop split across two events keeps its delta. The same for a level
      // nobody could see.
      this->tare_.value += box.lid_delta_g / 1000.0f - zero_kg;
      if (box.absent) this->continues_ = false;
    } else if (cat_inside) {
      this->continues_ = true;
      this->uncounted_s_ = cat_event ? 0 : duration;
    } else {
      if (low_end)
        this->low_hold_.sink(old_zero_kg, ms);
      else if (recovered || kind != BoxEventKind::NONE)
        this->low_hold_.clear();
      if (!std::isnan(this->raw_kg_)) {
        this->tare_.value = this->raw_kg_ - zero_kg;
        this->auto_tare_.value = 0;
        this->found_.value = 0;
      }
      this->continues_ = false;
    }

    this->set_cat_detected_(false);
    if (kind != BoxEventKind::NONE) this->maintenance_->trigger(box_event_str(kind));

    BlobEnd end;
    end.clock_valid = now.is_valid();
    end.hold = !end.clock_valid;
    end.id = end.clock_valid ? now.timestamp - duration : 0;
    end.ended = now.timestamp;
    end.duration_s = duration;
    end.samples = this->samples_;
    end.long_enough = long_enough;
    end.continued = continued;
    // Without a cat, one whose start or end nobody saw says nothing about the waste.
    end.low_end = low_end || silent || (this->partly_seen_ && !cat_event && kind == BoxEventKind::NONE);
    end.recovered_g = recovered ? sunk_kg * 1000.0f : 0.0f;
    end.silent = silent;
    end.visit = visit;
    end.box = &box;
    end.project = ESPHOME_PROJECT_NAME;
    end.version = ESPHOME_PROJECT_VERSION;
    end.build = running_build();
    this->journal_(end, cfg);
    this->write_();
  }
  // Closed by the timeout or by settled litter: the scale is still busy.
  if (this->active_.on()) this->begin_event_();
}

/** The verdict; null for an event too short, or one whose samples are gone. */
const StateResult *Litterbox::analyze_(int duration, int samples, bool long_enough, bool complete) {
  if (!long_enough) {
    ESP_LOGD(TAG, "Short event skipped: %d s, %d samples", duration, samples);
    return nullptr;
  }
  if (!complete) {
    // Refuse rather than guess. Waste, taring and the visit count still run.
    ESP_LOGE(TAG, "Visit not analysed: %d samples, only the last %d still readable", get_weight_buf().count(),
             SA_RING);
    return nullptr;
  }
  const StateResult &r = get_analyzer().finalize(get_weight_buf(), this->cat_weights_.value.data(), SA_MAX_CATS,
                                                 this->classification_threshold_->state);
  ESP_LOGI(TAG, "Visit: cat=%.0fg waste=%.0fg type=%s cat_idx=%d periods=%d dur=%ds", r.cat_weight, r.waste_weight,
           elimination_type_str(r.elimination_type), r.detected_cat, r.period_count, duration);
  return &r;
}

void Litterbox::score_visit_(const StateResult &visit, int duration, bool first, bool continued, bool low_end,
                             const BlobConfig &cfg) {
  if (first && !low_end) this->show_visit_(visit, duration);

  // Judged against the weights the visit started with. A continued event is
  // only a cat leaving, too little to go by.
  const VisitWobble wobble = score_wobble(get_weight_buf());
  if (!continued && !std::isnan(wobble.wobble_g)) {
    const float heaviest_g = *std::max_element(cfg.cat_weights_kg, cfg.cat_weights_kg + SA_MAX_CATS) * 1000.0f;
    WobbleMeter meter = {this->wobble_level_.value, this->wobble_clean_run_.value};
    meter.add(wobble.wobble_g > this->wobble_threshold_, wobble_cat_surely_in(visit, wobble.load_g, heaviest_g));
    this->wobble_level_.value = meter.level;
    this->wobble_clean_run_.value = meter.clean_run;
    this->scale_wobble_->publish_state(wobble.wobble_g);
    this->base_stability_->publish_state(meter.full());
  }
  if (visit.detected_cat >= 0 && !low_end) this->score_cat_(visit, first);
}

void Litterbox::show_visit_(const StateResult &visit, int duration) {
  this->elimination_type_->publish_state(elimination_type_str(visit.elimination_type));
  this->event_duration_->publish_state(duration);
  for (int i = 0; i < visit.period_count; i++) {
    if (visit.periods[i].state == AnalyzerState::ELIMINATING && visit.periods[i].std_dev >= 0.0f) {
      this->elimination_std_dev_->publish_state(visit.periods[i].std_dev);
      break;
    }
  }
}

void Litterbox::score_cat_(const StateResult &visit, bool first) {
  const int cat = visit.detected_cat;
  const float g = visit.weight_method == WeightMethod::REJECTED ? 0.0f : visit.cat_weight_avg;
  if (g > 0.0f && sa_plausible_weight(this->cat_weights_.value[cat] * 1000.0f, g)) {
    this->cat_weights_.value[cat] = g / 1000.0f;
  } else if (g > 0.0f) {
    ESP_LOGW(TAG, "Cat %d not updated: %.2f kg can't be the same cat", cat + 1, g / 1000.0f);
  }
  if (first) {
    const bool both = visit.elimination_type == EliminationType::BOTH;
    const int pee = both || visit.elimination_type == EliminationType::URINATION;
    const int poop = both || visit.elimination_type == EliminationType::DEFECATION;
    this->daily_visits_.value[cat]++;
    this->daily_pees_.value[cat] += pee;
    this->daily_poops_.value[cat] += poop;
    if (!this->clock_->now().is_valid()) {
      this->undated_.visits[cat]++;
      this->undated_.pees[cat] += pee;
      this->undated_.poops[cat] += poop;
    }
  }
  this->publish_cats_();
}

/** More than this is no waste: half the lightest cat. */
float Litterbox::heavy_kg_() const {
  float lightest = INFINITY;
  for (float w : this->cat_weights_.value)
    if (w > 0.0f) lightest = std::min(lightest, w);
  return 0.5f * lightest;
}

/** `kind` is box.kind, or NONE if that was taken back. */
void Litterbox::score_box_(const BoxEvent &box, BoxEventKind kind, float level_kg, float zero_g) {
  if (kind != BoxEventKind::DEEP_CLEAN && kind != BoxEventKind::TOP_UP && kind != BoxEventKind::SCOOP) return;
  if (kind == BoxEventKind::DEEP_CLEAN) {
    this->refill_.clear();
    this->measured_box_g_.value = box.box_measured_g - zero_g;
    this->measured_box_weight_->publish_state(this->measured_box_g_.value);
    if (this->auto_box_weight_.value) this->empty_box_weight_->change(roundf(this->measured_box_g_.value));
    this->stamp_deep_clean_();
  } else if (kind == BoxEventKind::TOP_UP) {
    this->refill_.refilled(box.litter_added_g, box.scooped ? NAN : this->litter_kg_, this->litter_added_g_, millis());
  } else {
    this->refill_.cleaned();
  }
  this->set_litter_(level_kg - (kind == BoxEventKind::DEEP_CLEAN && this->auto_box_weight_.value
                                    ? this->measured_box_g_.value
                                    : this->empty_box_weight_->state) /
                                   1000.0f);
  if (kind != BoxEventKind::SCOOP) this->set_litter_added_(box.litter_added_g);
  // A top-up empties nothing, unless it was scooped out in the same go.
  if (kind != BoxEventKind::TOP_UP || box.scooped) {
    this->set_waste_(0);
    this->set_visits_(0);
  }
  if (kind == BoxEventKind::TOP_UP && box.scooped) this->maintenance_->trigger("scoop");
}

/** What the weight now shows was wrong, and then the automatic raise of Full Litter Weight. */
void Litterbox::undo_raises_(const BoxEvent &box, BoxEventKind kind, float level_kg, float taken_g, bool can_come_off,
                             bool refill_off, bool refill_undone) {
  const uint32_t ms = millis();
  const float left_kg = level_kg - this->empty_box_weight_->state / 1000.0f;
  if (refill_off) {
    ESP_LOGI(TAG, "The %.0f g refill came off again: taken back", this->refill_.added_g());
    const float litter_kg = refill_undone ? this->refill_.litter_before_kg() : NAN;
    this->set_litter_(std::isnan(litter_kg) ? left_kg : litter_kg);
    this->set_litter_added_(this->refill_.added_before_g());
    const float full_kg = this->refill_.full_before_kg(this->full_litter_weight_->state);
    if (!std::isnan(full_kg)) {
      this->full_litter_weight_->change(full_kg);
      this->raise_.full_is(full_kg);
    }
    this->refill_.clear();
  }
  this->raise_.check(this->full_litter_weight_->state, kind == BoxEventKind::DEEP_CLEAN, ms);
  const float back_kg = can_come_off ? this->raise_.back_to(taken_g, left_kg, this->min_top_up_weight_) : NAN;
  if (!std::isnan(back_kg)) {
    if (back_kg < this->full_litter_weight_->state) {
      ESP_LOGI(TAG, "What raised Full Litter Weight came off again: back to %.1f kg", back_kg);
      this->full_litter_weight_->change(back_kg);
    }
    if (!refill_off) this->set_litter_(left_kg);
    this->raise_.clear();
  }

  const float full_kg = this->full_litter_weight_->state;
  if (this->auto_full_litter_.value && (kind == BoxEventKind::TOP_UP || kind == BoxEventKind::DEEP_CLEAN) &&
      full_kg > 0.0f && this->litter_kg_ > full_kg) {
    const float raised_kg = ceilf(this->litter_kg_ * 10.0f) / 10.0f;
    if (kind == BoxEventKind::TOP_UP) this->refill_.raised(full_kg, raised_kg);
    this->raise_.raised(full_kg, raised_kg, ms);
    this->full_litter_weight_->change(raised_kg);
  }
}

/**
 * A visit ends with whatever the cat left behind on the scale. Unless the cat
 * is the thing still on it: the timeout fires when a cat sits dead still, and
 * taring then would bake its weight into the litter. True holds the tare and
 * lets the next event (the cat leaving) add the waste. Once only: something
 * that holds this still through two timeouts is not a cat.
 */
bool Litterbox::score_waste_(bool cat_event, bool first, bool continued, bool low_end, float end_kg) {
  if (cat_event && first && !low_end) this->set_visits_(this->visits_ + 1);
  if (end_kg > this->heavy_kg_()) {
    if (!continued && this->active_.on()) {
      ESP_LOGI(TAG, "%.2f kg still on the scale, waiting for it to leave", end_kg);
      return true;
    }
    ESP_LOGW(TAG, "%.2f kg sat through two timeouts; taring without counting waste", end_kg);
    return false;
  }
  // Without a cat only what judge_totals_ found after a start, which no visit has counted yet.
  if (end_kg > 0.0f && (cat_event || continued || this->found_.value > 0.0f))
    this->set_waste_(this->waste_g_ + end_kg * 1000.0f);
  return false;
}

/**
 * Finish the visit's journal entry: the last samples still in RAM, then the
 * trailer, then the headers. Whoever takes the records gets it from there;
 * nothing here waits for the network. Without an entry there is no record: the
 * early samples of anything longer than the ring are gone.
 */
void Litterbox::journal_(const BlobEnd &end, const BlobConfig &cfg) {
  VisitStore &store = get_visit_store();
  WeightBuffer &buf = get_weight_buf();
  uint8_t header[8];
  VisitRecorder::header(header, buf.count());
  const HeldVisit held{VisitRecorder::time_gap(buf.count()), up_ms(), end.duration_s};
  const bool done = store.drain(8 + 2 * buf.count()) &&
                    get_visit_recorder().write_trailer(
                        buf, end, cfg, [&store](const char *d, size_t n) { return store.append(d, n); }) > 0 &&
                    store.close(header, end.hold ? &held : nullptr);
  if (!done) ESP_LOGW(TAG, "Visit %lld not recorded: no journal entry", (long long) end.id);
}

/** What the analysis runs under, for the record. */
BlobConfig Litterbox::blob_config_() const {
  BlobConfig cfg{};
  // The weights the visit started with: set_cat_weight may have changed them since.
  for (int i = 0; i < SA_MAX_CATS; i++) {
    cfg.cat_weights_kg[i] = get_analyzer().known_weight_g(i) / 1000.0f;
    cfg.cat_names[i] = this->cat_names_.value[i].data();
  }
  cfg.sd_threshold_g = this->classification_threshold_->state;
  cfg.tare_kg = this->tare_.value;
  cfg.auto_tare_kg = this->auto_tare_.value;
  cfg.spike_threshold_kg = this->spike_threshold_;
  cfg.vibration_threshold_kg = this->vibration_threshold_;
  cfg.activity_off_s = this->activity_off_delay_;
  cfg.event_timeout_s = this->event_timeout_;
  cfg.box = get_box_monitor().config();
  cfg.calibration = {this->calibration_coefficient_.value, this->calibration_tare_.value,
                     static_cast<time_t>(this->calibrated_at_.value), this->zero_drift_g_.value};
  return cfg;
}

// ---------------------------------------------------------------------------
// Waste, visits and litter across a restart

void Litterbox::load_totals_() {
  if (!this->totals_.load() && !this->adopt_yaml_totals_()) return;
  if (came_straight_back(esp_reset_reason()) && !this->totals_.value.in_doubt) return this->restore_totals_();
  this->totals_.value.in_doubt = 1;
  this->totals_.save();
  global_preferences->sync();
}

/** The first start after a firmware that kept each total by itself, as globals in the YAML. */
bool Litterbox::adopt_yaml_totals_() {
  Kept<float> waste_g{0x008f16ac, NAN}, visits{0x6e5bf7e4, NAN}, litter_kg{0x66a0c2fd, NAN};
  const int found = waste_g.load() + visits.load() + litter_kg.load();
  this->totals_.value = {waste_g.value, visits.value, litter_kg.value, 0};
  return found > 0;
}

void Litterbox::restore_totals_() {
  const Totals kept = this->totals_.value;
  if (!std::isnan(kept.waste_g)) this->set_waste_(kept.waste_g);
  if (!std::isnan(kept.visits)) this->set_visits_(kept.visits);
  if (!std::isnan(kept.litter_kg)) this->set_litter_(kept.litter_kg);
}

/**
 * Once after every start, when the scale is quiet and before the tare moves:
 * whatever went on as the box started opened no event. Lighter is unknown, not
 * a scoop: the level can sink that much by itself. Heavier is unknown only after
 * a power cut; otherwise it is a visit's waste, and is added with the next
 * event of 10 s or more.
 */
void Litterbox::judge_totals_() {
  if (this->weighed_ || std::isnan(this->raw_kg_) || get_box_monitor().absent()) return;
  this->weighed_ = true;
  const bool in_doubt = this->totals_.value.in_doubt;
  this->totals_.value.in_doubt = 0;
  const float above_kg = this->raw_kg_ - this->tare_.value - this->auto_tare_.value;
  const float moved_g = (above_kg - this->found_.value) * 1000.0f;
  const bool same = fabsf(moved_g) <= -this->min_clean_event_weight_;
  const bool known = same || (moved_g > 0 && !in_doubt);
  ESP_LOGI(TAG, "Box %+.0f g since before the start: waste, visits and litter %s", moved_g,
           known ? "are as before" : "unknown until it is cleaned");
  if (!known) {
    this->forget_totals_();
    // What comes next is judged from here. With something on it, the event does that.
    if (!this->open_ && !this->active_.on()) {
      this->tare_.value = this->raw_kg_;
      this->auto_tare_.value = 0;
      this->found_.value = 0;
    }
  } else if (in_doubt) {
    this->restore_totals_();
  }
  if (known && !same && !this->active_.on()) this->found_.value = above_kg;
  if (!same || this->in_at_start_) this->missed_visit_();
  this->publish_minutely_();
  this->write_();
}

/** For a setup that begins before judge_totals_ had a box to weigh. After a power cut nobody saw what went on. */
void Litterbox::start_without_box_() {
  if (this->weighed_) return;
  this->weighed_ = true;
  if (this->totals_.value.in_doubt) {
    this->totals_.value.in_doubt = 0;
    this->forget_totals_();
  }
  this->missed_visit_();
  this->publish_minutely_();
  this->write_();
}

/** Unknown until the box is cleaned. */
void Litterbox::forget_totals_() {
  this->set_waste_(NAN);
  this->set_visits_(NAN);
  this->set_litter_(NAN);
}

void Litterbox::load_last_visit_() {
  // Nothing kept: a new box, or a build that didn't keep it.
  if (!this->last_visit_.load()) this->last_visit_.value.missed_to = UNDATED;
  this->date_last_visit_();
}

/** A cat may have been in until now, unseen. */
void Litterbox::missed_visit_() {
  this->last_visit_.value.missed_to = UNDATED;
  this->missed_ms_ = millis();
  this->date_last_visit_();
}

void Litterbox::date_last_visit_() {
  const auto now = this->clock_->now();
  if (!now.is_valid()) return;
  date(this->last_visit_.value.at, this->visit_ms_, millis(), now.timestamp);
  date(this->last_visit_.value.missed_to, this->missed_ms_, millis(), now.timestamp);
  date(this->visit_summary_.at, this->summary_visit_ms_, millis(), now.timestamp);
  date(this->maintenance_summary_.at, this->summary_maintenance_ms_, millis(), now.timestamp);
}

bool Litterbox::cat_in_since(time_t at) const {
  const LastVisit &last = this->last_visit_.value;
  return !this->weighed_ || last.at == UNDATED || last.missed_to == UNDATED || last.at >= at ||
         last.missed_to >= at;
}

// ---------------------------------------------------------------------------
// The cats

/** Negative would make every reading match the cat; grams would make none. */
static bool is_cat_weight(float kg) { return kg >= 0.0f && kg <= 20.0f; }
static constexpr const char *BAD_WEIGHT = "The weight must be 0-20 kg (0: not known)";

static std::string trimmed(const std::string &name) {
  const size_t first = name.find_first_not_of(' ');
  return first == std::string::npos ? "" : name.substr(first, name.find_last_not_of(' ') - first + 1);
}

/** Whether the cat in `place` can go by this name; -1 for one that has no place yet. */
bool Litterbox::can_be_called_(const std::string &cat, int place) {
  if (cat.empty()) return this->refuse_cat_("A cat needs a name");
  if (cat.size() >= CatName{}.size()) return this->refuse_cat_("The name is too long: 23 bytes at most");
  // It goes into the visit records and MQTT topics as it is.
  for (unsigned char c : cat)
    if (c < 0x20 || c == 0x7f || strchr("\"\\/+#", c) != nullptr)
      return this->refuse_cat_("The name can't have quotes, line breaks or any of \\ / + #");
  const int same = this->find_cat_(cat);
  if (same >= 0 && same != place) return this->refuse_cat_("There is a cat with that name already");
  // A cat called Raw would have the scale's Raw Weight.
  char buf[ENTITY_NAME_BUF_SIZE];
  for (sensor::Sensor *other : App.get_sensors())
    for (const CatSensor *own : this->cat_sensors_[0].all())
      if (str_equals_case_insensitive(other->get_name_to(buf).str(), cat + " " + own->what()) &&
          !this->is_cat_sensor_(other))
        return this->refuse_cat_("One of the box's own sensors goes by that name");
  return true;
}

bool Litterbox::add_cat(const std::string &name, float kg) {
  const std::string cat = trimmed(name);
  if (!this->can_be_called_(cat, -1)) return false;
  if (!is_cat_weight(kg)) return this->refuse_cat_(BAD_WEIGHT);
  const int place = this->find_cat_("");
  if (place < 0) return this->refuse_cat_("The box knows 5 cats already; remove one first");
  this->change_cat_(place, cat, kg);
  // Back before it was gone: the same cat, but maybe weighed anew.
  if (!this->cat_changes_(place) && kg > 0.0f) this->cat_weights_.value[place] = kg;
  return true;
}

bool Litterbox::remove_cat(const std::string &name) {
  const int cat = name.empty() ? -1 : this->find_cat_(name);
  if (cat < 0) return this->refuse_cat_("There is no cat with that name");
  this->change_cat_(cat, "", 0);
  return true;
}

bool Litterbox::rename_cat(const std::string &name, const std::string &new_name) {
  const int cat = name.empty() ? -1 : this->find_cat_(name);
  if (cat < 0) return this->refuse_cat_("There is no cat with that name");
  const std::string wanted = trimmed(new_name);
  if (!this->can_be_called_(wanted, cat)) return false;
  // One that is still to be added is just added under the new name.
  const bool renamed = !this->cat_changes_(cat);
  this->change_cat_(cat, wanted, this->cat_weight(cat));
  this->renamed_[cat] = renamed;
  return true;
}

bool Litterbox::set_cat_weight(int cat, float kg) {
  if (cat < 0 || cat >= (int) MAX_CATS || !*this->cat_name(cat))
    return this->refuse_cat_("There is no cat with that number");
  if (!is_cat_weight(kg)) return this->refuse_cat_(BAD_WEIGHT);
  this->cat_error_ = "";
  if (this->cat_changes_(cat)) {
    this->wanted_weights_[cat] = kg;
    return true;
  }
  if (this->open_) {  // the end of a visit stores what its cat weighed
    this->waiting_kg_[cat] = kg;
    this->cats_wanted_ = true;
    return true;
  }
  this->cat_weights_.value[cat] = kg;
  this->publish_cats_();
  return true;
}

bool Litterbox::refuse_cat_(const char *why) {
  ESP_LOGW(TAG, "Cats not changed: %s", why);
  this->cat_error_ = why;
  return false;
}

/** Its place, or -1. Looking for "" finds the first place free. */
int Litterbox::find_cat_(const std::string &name) const {
  for (size_t i = 0; i < MAX_CATS; i++)
    if (str_equals_case_insensitive(this->cat_name(i), name)) return i;
  return -1;
}

void Litterbox::change_cat_(size_t cat, const std::string &name, float kg) {
  this->cat_error_ = "";
  this->wanted_names_[cat] = {};
  std::copy(name.begin(), name.end(), this->wanted_names_[cat].begin());
  this->wanted_weights_[cat] = kg;
  this->waiting_kg_[cat] = NAN;
  this->renamed_[cat] = false;
  this->cats_wanted_ = true;
}

/** Only between visits: the verdict goes by the places the visit began with. */
void Litterbox::apply_cats_() {
  this->cats_wanted_ = false;
  bool weighed = false, changed = false;
  for (size_t i = 0; i < MAX_CATS; i++) {
    if (std::isnan(this->waiting_kg_[i])) continue;
    this->cat_weights_.value[i] = this->waiting_kg_[i];
    this->waiting_kg_[i] = NAN;
    weighed = true;
  }
  if (weighed) this->publish_cats_();
  for (size_t i = 0; i < MAX_CATS; i++) {
    // Removed and added again before it got here: still the same cat.
    if (this->wanted_names_[i] == this->cat_names_.value[i]) continue;
    ESP_LOGI(TAG, "Cat %u: '%s' is now '%s'", (unsigned) i + 1, this->cat_names_.value[i].data(), this->cat_name(i));
    if (this->cat_changes_(i)) {
      this->cat_weights_.value[i] = this->wanted_weights_[i];
      this->daily_visits_.value[i] = this->daily_pees_.value[i] = this->daily_poops_.value[i] = 0;
      this->undated_.visits[i] = this->undated_.pees[i] = this->undated_.poops[i] = 0;
    }
    this->cat_names_.value[i] = this->wanted_names_[i];
    changed = true;
  }
  this->renamed_ = {};
  if (weighed || changed) this->save_();
  if (!changed) return;
#if defined(USE_API) || defined(USE_WEBSERVER)
  this->restart_wanted_ = true;
  this->restart_wanted_ms_ = millis();
#else
  this->name_cat_sensors_();  // nobody has seen them
  this->publish_cats_();
#endif
}

void Litterbox::restart_() {
  ESP_LOGI(TAG, "Restarting to show the new cats");
  this->save_();
  App.safe_reboot();
}

void Litterbox::load_cats_() {
  if (!this->cat_names_.load()) {
    for (size_t i = 0; i < MAX_CATS; i++) {
      char *name = this->cat_names_.value[i].data();
      if (i < this->first_cats_.size())
        strncpy(name, this->first_cats_[i], CatName{}.size() - 1);
      else if (this->cat_weights_.value[i] > 0.0f)  // from before cats had names here
        snprintf(name, CatName{}.size(), "Cat %u", (unsigned) i + 1);
    }
  }
  this->wanted_names_ = this->cat_names_.value;
  this->name_cat_sensors_();
}

void Litterbox::name_cat_sensors_() {
  for (size_t i = 0; i < MAX_CATS; i++)
    for (CatSensor *own : this->cat_sensors_[i].all()) own->belong_to(this->cat_names_.value[i].data());
}

bool Litterbox::is_cat_sensor_(const sensor::Sensor *sensor) const {
  for (const CatSensors &cat : this->cat_sensors_)
    for (const CatSensor *own : cat.all())
      if (own == sensor) return true;
  return false;
}

// ---------------------------------------------------------------------------
// What can be asked of it

void Litterbox::reset_clean() {
  // The hand on the button is on the scale too.
  this->reset_clean_.start(millis());
  this->poll_reset_clean_();
}

void Litterbox::weigh_empty_box() {
  this->weigh_empty_box_.start(millis());
  this->poll_weigh_empty_box_();
}

/** Once the scale is still, but not after 10 s. */
void Litterbox::poll_weigh_empty_box_() {
  if (!this->weigh_empty_box_.on()) return;
  if (this->vibrating_.on() && this->weigh_empty_box_.running(millis())) return;
  this->weigh_empty_box_.stop();
  const float g = this->raw_kg_ * 1000.0f;
  if (this->vibrating_.on() || this->watch_.silent() || std::isnan(g)) {
    ESP_LOGW(TAG, "Empty Box Weight not set: reading isn't stable");
    return;
  }
  // A bare board, or more than the setting allows: not an empty box.
  if (g < this->box_off_tolerance_ || g > 10000.0f) {
    ESP_LOGW(TAG, "Empty Box Weight not set: %.0f g isn't an empty box", g);
    return;
  }
  this->empty_box_weight_->change(roundf(g));
  ESP_LOGI(TAG, "Empty Box Weight set to %.0f g", roundf(g));
}

void Litterbox::take_as_full() {
  if (this->hold_.on) {
    ESP_LOGW(TAG, "Full Litter Weight not set: the box is being set up");
    return;
  }
  // The setting goes by 0.1 kg: less than half of that would be 0, "not set".
  const float kg = roundf(this->litter_kg_ * 10.0f) / 10.0f;
  if (!(kg > 0.0f && kg <= 20.0f)) {
    ESP_LOGW(TAG, "Full Litter Weight not set: Litter Remaining is %.2f kg", this->litter_kg_);
    return;
  }
  this->full_litter_weight_->change(kg);
  this->publish_minutely_();
  ESP_LOGI(TAG, "Full Litter Weight set to %.1f kg", kg);
}

/** Once the scale is still, but not after 10 s: its level would be anything. */
void Litterbox::poll_reset_clean_() {
  if (!this->reset_clean_.on()) return;
  const bool in_time = this->reset_clean_.running(millis());
  if (this->vibrating_.on() && in_time) return;
  this->reset_clean_.stop();
  if (this->hold_.on) {
    ESP_LOGW(TAG, "Not reset: the box is being set up");
    return;
  }
  if (std::isnan(this->raw_kg_) || this->watch_.silent() || this->vibrating_.on()) {
    ESP_LOGW(TAG, "Not reset: the scale %s",
             this->vibrating_.on() && !this->watch_.silent() ? "never stood still" : "gives no weight");
    return;
  }
  this->drop_event_();
  this->tare_here_();
  this->weighed_ = true;
  this->totals_.value.in_doubt = 0;
  this->setup_doubt_ = false;
  this->set_waste_(0);
  this->set_visits_(0);
  this->set_litter_(this->raw_kg_ - this->empty_box_weight_->state / 1000.0f);
  this->write_();
}

/** Forget the open event. The tare and the totals stay. */
void Litterbox::drop_event_() {
  this->end_held_ = this->partly_seen_ = false;
  this->low_hold_.clear();
  this->refill_.clear();
  this->cancel_timeout("event_timeout");
  this->open_ = false;
  // Nothing to record, but the entry must be let go or the next visit can't open one.
  get_visit_store().discard();
  this->continues_ = false;
  this->set_cat_detected_(false);
}

/** What is on the scale now is the new zero. */
void Litterbox::tare_here_() {
  this->tare_.value = this->raw_kg_;
  this->auto_tare_.value = 0;
  this->found_.value = 0;
}

void Litterbox::measure_noise() {
  get_box_monitor().start_noise_probe(300 * 10);
  this->scale_noise_test_->publish_state("Measuring… (5 min, hands off)");
}

void Litterbox::reset_deep_clean(time_t at) { this->stamp_deep_clean_(at); }

void Litterbox::stamp_deep_clean_(time_t at) {
  const auto now = this->clock_->now();
  // An unsynced clock reads as seconds since boot; stamping that would put the
  // due date fifty years in the past.
  if (at != 0)
    this->litter_changed_.value = at;
  else if (now.is_valid())
    this->litter_changed_.value = now.timestamp;
  else
    ESP_LOGW(TAG, "Deep clean not stamped: clock not synced yet");
  this->publish_minutely_();
}

const char *Litterbox::calibration_state() const {
  switch (this->step_) {
    case Step::TARE: return "taring";
    case Step::WEIGHT: return "weighing";
    case Step::NONE: break;
  }
  return this->calibration_tared() ? "tared" : nullptr;
}

void Litterbox::calibrate_next() {
  if (this->calibration_tared())
    this->calibrate_weight(this->calibration_known_weight_->state / 1000.0f);
  else
    this->calibrate_tare();
}

void Litterbox::calibrate_tare() {
  if (this->step_ != Step::NONE) return;
  ESP_LOGI(TAG, "Calibration: waiting for a stable reading of the empty scale");
  this->calibration_tare_new_ = NAN;
  this->calibration_error_ = "";
  this->calibration_step_->publish_state("Taring…");
  this->step_ = Step::TARE;
  this->step_ms_ = millis();
  this->averaged_.start();
}

void Litterbox::calibrate_weight(float known_kg) {
  if (this->step_ != Step::NONE) return;
  if (!this->calibration_tared() || !(known_kg > 0.0f)) {
    ESP_LOGE(TAG, "Calibration: tare first, and pass a known weight above 0 kg");
    return;
  }
  ESP_LOGI(TAG, "Calibration: waiting for a stable reading of %.3f kg", known_kg);
  this->calibration_error_ = "";
  this->calibration_step_->publish_state("Measuring…");
  this->step_ = Step::WEIGHT;
  this->step_ms_ = millis();
  this->step_known_kg_ = known_kg;
  this->averaged_.start();
}

/**
 * Tried after every reading. Finishes the step if the last 5 s will do; else
 * answers what is wrong with them, and whether it is the zero of the first step.
 */
const char *Litterbox::try_calibration_step_(bool &zero_spoilt) {
  zero_spoilt = false;
  if (!this->averaged_.ready()) return "Not enough readings came";
  const AveragedReading::Result now = this->averaged_.result();
  if (now.stuck) return "The scale gives the same reading all the time, or is at the end of its range";

  if (this->step_ == Step::TARE) {
    if (now.spread > this->calibration_noise_) return "The scale never stood still";
    this->set_calibration_zero_(now);
    return nullptr;
  }

  // Only now is a gram known, so both steps are judged in it. Without the weight
  // a gram is next to nothing, and the noise is far over the limit. A quarter of
  // vibration_threshold (5 g): with twice that the box would hardly ever rest.
  const float per_kg = (now.mean - this->calibration_tare_new_) / this->step_known_kg_;
  const float most = fabsf(per_kg) * this->vibration_threshold_ / 4;
  if (per_kg == 0.0f || now.spread > most) return "The weight made no clear difference, or never stood still";
  // The other way round than before, and by the old calibration the board is bare
  // now: the weight was on in the first step. That happens after a first step
  // that was lost unseen, so take this one for it.
  const float old_per_kg = this->calibration_coefficient_.value;
  if (this->calibration().valid() && (per_kg < 0) != (old_per_kg < 0) &&
      fabsf((now.mean - this->calibration_tare_.value) / old_per_kg) * 1000.0f < this->box_off_tolerance_) {
    this->calibration_error_ = "The board looks bare, so this counted as the first step: now put the weight on";
    ESP_LOGW(TAG, "Calibration: %s", this->calibration_error_);
    this->set_calibration_zero_(now);
    return nullptr;
  }
  if (this->calibration_tare_spread_ > most) {
    zero_spoilt = true;
    return "The bare board wasn't still enough";
  }
  this->apply_calibration_(this->calibration_tare_new_, per_kg);
  ESP_LOGI(TAG, "Calibrated: zero at %.2f counts, %.2f counts/kg, spread %.1f g", this->calibration_tare_.value,
           per_kg, now.spread / fabsf(per_kg) * 1000.0f);
  return nullptr;
}

/** Every way to a new calibration ends here. */
void Litterbox::apply_calibration_(float zero_counts, float counts_per_kg) {
  const bool first = !this->calibration().valid();
  const ScaleCal was{this->calibration_tare_.value, this->calibration_coefficient_.value};
  const ScaleCal now{zero_counts, counts_per_kg};
  if (this->hold_.on && first) this->hold_.fresh = true;
  this->tare_.value = first ? 0.0f : carried_tare_kg(was, now, this->tare_.value + this->auto_tare_.value);
  this->auto_tare_.value = 0;
  if (first) this->found_.value = 0;
  this->low_hold_.clear();
  this->refill_.clear();
  this->calibration_tare_.value = zero_counts;
  this->calibration_coefficient_.value = counts_per_kg;
  this->calibration_tare_new_ = NAN;
  this->step_ = Step::NONE;  // one still waiting has lost its zero
  // What an open event has read of the bare board was by the old calibration.
  get_box_monitor().recalibrated(this->tare_.value * 1000.0f);
  this->zero_drift_g_.value = NAN;
  this->zero_drift_->publish_state(NAN);
  const auto time = this->clock_->now();
  this->calibrated_at_.value = time.is_valid() ? time.timestamp : 0;  // unknown beats 1970
  this->calibration_count_++;
  this->calibration_step_->publish_state("Calibrated");
  this->publish_minutely_();
}

/** The first step is done. The second has to come within CALIBRATION_ZERO_MS. */
void Litterbox::set_calibration_zero_(const AveragedReading::Result &reading) {
  this->step_ = Step::NONE;
  this->calibration_tare_new_ = reading.mean;
  this->calibration_tare_spread_ = reading.spread;
  this->calibration_step_->publish_state("Add weight, press again");
  ESP_LOGI(TAG, "Calibration: zero at %.0f counts, spread %.0f. Now put the known weight on", reading.mean,
           reading.spread);
}

/** Its time limits: for a step, and for a zero that waits for the known weight. */
void Litterbox::poll_calibration_() {
  // Not the loop's: a step can start after that, later in the same loop.
  const uint32_t now = millis();
  if (this->step_ != Step::NONE) {
    if (now - this->step_ms_ < CALIBRATION_STEP_MS) return;
    bool zero_spoilt;
    const char *problem = this->try_calibration_step_(zero_spoilt);
    if (problem == nullptr) return;
    if (zero_spoilt) this->calibration_tare_new_ = NAN;
    this->calibration_error_ = problem;
    this->step_ = Step::NONE;
    this->calibration_step_->publish_state(this->calibration_tared() ? "No weight seen or moved – press to try again"
                                                                     : "Tare failed – press to retry");
    ESP_LOGE(TAG, "Calibration: %s. %s", problem,
             this->calibration_tared() ? "Try the known weight again." : "Start again with the bare board.");
  } else if (this->calibration_tared() && now - this->step_ms_ >= CALIBRATION_ZERO_MS) {
    this->calibration_tare_new_ = NAN;
    this->calibration_step_->publish_state("Expired – press to re-tare");
    ESP_LOGW(TAG, "Calibration: no known weight came. Start again with the bare board.");
  }
}

// ---------------------------------------------------------------------------
// Settings, counters, entities

void Litterbox::configure_box_() {
  BoxConfig cfg;
  const float box_g = this->empty_box_weight_->state;
  cfg.box_g = std::isnan(box_g) ? 0.0f : box_g;
  cfg.off_tol_g = this->box_off_tolerance_;
  cfg.empty_tol_g = this->box_empty_tolerance_;
  cfg.lift_g = this->monitor_lift_threshold_;
  cfg.return_tol_g = this->lift_return_tolerance_;
  cfg.top_up_min_g = this->min_top_up_weight_;
  cfg.scoop_min_g = -this->min_clean_event_weight_;
  cfg.scoop_min_s = this->min_clean_event_duration_;
  cfg.settle_s = this->top_up_settle_time_;
  cfg.inert_sigma_g = this->still_limit_->state;
  cfg.lid_g = std::isnan(this->lid_weight_->state) ? 0.0f : this->lid_weight_->state;
  cfg.lid_tol_g = this->lid_tolerance_;
  cfg.lid_hold_s = this->lid_hold_time_;
  cfg.dig_s = this->dig_time_;
  get_box_monitor().configure(cfg);
}

/** Start the daily counters over once the date has moved on, with what came before the clock was set. */
void Litterbox::roll_daily_counters_() {
  const auto now = this->clock_->now();
  if (!now.is_valid()) return;
  const DailyCounts undated = std::exchange(this->undated_, {});
  const int today = now.year * 1000 + now.day_of_year;
  if (today == this->daily_day_.value) return;
  // Unset, on the first boot: today's counts are today's.
  if (this->daily_day_.value != 0) {
    this->daily_visits_.value = undated.visits;
    this->daily_pees_.value = undated.pees;
    this->daily_poops_.value = undated.poops;
    this->publish_cats_();
  }
  this->daily_day_.value = today;
}

void Litterbox::set_waste_(float g) { this->waste_weight_->publish_state(this->waste_g_ = g); }
void Litterbox::set_litter_added_(float g) { this->litter_added_->publish_state(this->litter_added_g_ = g); }
void Litterbox::set_visits_(float n) { this->visits_since_clean_->publish_state(this->visits_ = n); }
void Litterbox::set_litter_(float kg) { this->litter_remaining_->publish_state(this->litter_kg_ = kg); }

void Litterbox::publish_cats_() {
  for (size_t i = 0; i < MAX_CATS; i++) {
    if (!this->cat_names_.value[i][0]) continue;
    const CatSensors &cat = this->cat_sensors_[i];
    const float kg = this->cat_weights_.value[i];
    // 0 means "not set" everywhere else.
    cat.weight->publish_state(kg > 0.0f ? kg : NAN);
    cat.daily_visits->publish_state(this->daily_visits_.value[i]);
    cat.daily_pees->publish_state(this->daily_pees_.value[i]);
    cat.daily_poops->publish_state(this->daily_poops_.value[i]);
  }
}

time_t Litterbox::now() const {
  const ESPTime now = this->clock_->now();
  return now.is_valid() ? now.timestamp : 0;
}

BoxStatus Litterbox::status() const {
  BoxStatus s{};
  s.waste_g = this->waste_g_;
  s.visits_since_clean = this->visits_;
  s.litter_kg = this->litter_kg_;
  s.box_g = this->empty_box_weight_->state;
  s.litter_full_kg = this->full_litter_weight_->state;
  s.deep_clean_days = this->litter_change_interval_->state;
  s.classification_g = this->classification_threshold_->state;
  if (this->litter_changed_.value != 0)
    s.deep_clean_due = this->litter_changed_.value + (time_t) (s.deep_clean_days * 86400.0f);
  s.scale_kg = this->on_scale_kg();
  s.tared_kg = this->tared_kg_;
  s.box_state = this->box_shown_ ? box_state_str(this->shown_box_) : nullptr;
  s.base_unstable = this->wobble_level_.value >= WobbleMeter::FULL;
  // Both keep their last state while the scale is silent.
  s.cat_inside = !std::isnan(s.scale_kg) && (this->occupied_ || this->cat_on_.on());
  s.still = this->vibrating_.known() && !this->vibrating_.on();
  const bool rests = !this->active_.on() && this->box_shown_ && this->shown_box_ == BoxState::NORMAL;
  s.litter_now_kg = rests && s.box_g > 0 ? s.scale_kg - (s.box_g + s.waste_g) / 1000.0f : NAN;
  s.zero_drift_g = this->zero_drift_->state;
  s.wobble_g = this->scale_wobble_->state;
  s.measured_box_g = this->measured_box_weight_->state;
  s.visits_today = this->daily_visits_.value;
  s.pees_today = this->daily_pees_.value;
  s.poops_today = this->daily_poops_.value;
  s.last_visit = this->visit_summary_;
  s.last_maintenance = this->maintenance_summary_;
  if (s.last_visit.at == UNDATED) s.last_visit.at = 0;
  if (s.last_maintenance.at == UNDATED) s.last_maintenance.at = 0;
  return s;
}

/** What moves with time or with a setting. */
void Litterbox::publish_minutely_() {
  const float full = this->full_litter_weight_->state;
  this->litter_level_->publish_state(full > 0.0f && !std::isnan(this->litter_kg_)
                                         ? clamp(this->litter_kg_ / full * 100.0f, 0.0f, 100.0f)
                                         : NAN);

  // Unknown until the first reset: "0 days" would claim a deadline nobody set.
  // Fractional so the last day still counts down, negative once overdue.
  const time_t changed = this->litter_changed_.value;
  const double due = changed + (double) this->litter_change_interval_->state * 86400;
  const auto now = this->clock_->now();
  this->deep_clean_timer_->publish_state(changed != 0 && now.is_valid() ? (due - now.timestamp) / 86400 : NAN);
  // The due moment itself needs no clock, so API clients get it at once.
  this->deep_clean_due_->publish_state(changed != 0 ? due : NAN);
  this->calibration_last_performed_->publish_state(this->calibrated_at_.value != 0 ? this->calibrated_at_.value : NAN);
}

}  // namespace esphome::litterbox
