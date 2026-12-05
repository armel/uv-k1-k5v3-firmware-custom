#!/bin/sh
cd "$(dirname "$0")"; cc -std=gnu11 -O1 -g -w -fsanitize=address,undefined -DENABLE_K10 -Istub -I../../App test.c -lm -o /tmp/k10_stream_test && /tmp/k10_stream_test
