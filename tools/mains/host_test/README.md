# Host tests for the mains box

Run from the firmware's folder; each prints `ALL OK`.

```sh
c++ -std=c++17 -Wall -Itools/mains/host_test/stub -I. tools/mains/host_test/store_test.cpp -o /tmp/store_test && /tmp/store_test
```

- `messages_test.cpp`: `stats` and `live`, and when they go out. With any argument it prints one `stats`.
- `orders_test.cpp`: what the app may ask. No stubs needed for these two.
- `store_test.cpp`: visits that end before the time is known, with the power cut after every byte written.
