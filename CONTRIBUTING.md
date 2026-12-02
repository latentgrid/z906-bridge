# Contributing

Bug reports, ideas and pull requests are welcome.

Before you open a pull request, run the tests:

```sh
cd firmware && cc -std=c11 -Wall -Wextra -Imain test/test_proto.c main/z906_proto.c -o test_proto && ./test_proto
```
