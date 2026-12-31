# The box's own page

`components/box_page` is one page for every kind of box: `status.html` leaves out what a box doesn't send.

- `tools/box_page_test/run.sh`: the tests: the JSON the box answers (`status_json.h`), then the next line.
- `node tools/box_page_test/logic.test.js`: what it says about the box. Prints `ALL OK`.
- `python3 tools/box_page_test/mock.py`: the page with a pretend mains box (port 8771) and battery box (8772).
