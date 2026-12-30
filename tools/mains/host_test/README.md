# Host tests for the mains box

Run from the firmware's folder; each prints `ALL OK`.

```sh
c++ -std=c++17 -Wall -Itools/mains/host_test/stub -I. tools/mains/host_test/store_test.cpp -o /tmp/store_test && /tmp/store_test
```

- `capture_test.cpp`: averaging raw counts (`components/scale_source`), and when that fails. No stubs either.
- `messages_test.cpp`: `stats` and `live`, and when they go out. With any argument it prints one `stats`.
- `orders_test.cpp`: what the app may ask. No stubs needed for these two.
- `setup_page_test.cpp`: what the setup page's requests are answered and what it is told (`components/setup_page`). No stubs.
- `setup_test.cpp`: what a new calibration does to the tare, which ones are refused, and how a hold ends. No stubs either.
- `store_test.cpp`: visits that end before the time is known, with the power cut after every byte written; and visits that can't be sent.
