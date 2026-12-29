# tui frame timing

`timing.tdm` measures the wall time of one full frame of the `tui` framebuffer
with no terminal attached (`tui.present()` returns the bytes instead of writing
them). Two frames a real TUI draws:

| scenario | what one frame does |
| --- | --- |
| `log-10000` | clears a 100x30 grid, draws a title bar, all 10,000 lines of a log (the viewport clips what is off-screen), a footer, and presents while scrolled one line per frame |
| `table-200` | clears the grid, draws a box, a header row and all 200 rows across six columns, a footer, and presents while scrolled one row per frame |

Each frame is timed from the `os.hrtime()` pair before `tui.clear()` to the
pair after `tui.present()`. The harness prints one JSON line per scenario with
the median, p95 and worst frame in milliseconds, and the bytes presented per
frame.

```
./bench/tui/run.sh              # 60 frames per scenario
./bench/tui/run.sh --frames 120
./bench/tui/run.sh --only table # just the 200-row table
```

## Numbers

Measured on beasted (x86_64, 4 cores, load average 3.7-5.1), 60 frames per
scenario, binary built with `bin/tandem build bench/tui/timing.tdm` and no
extra flags, 5 runs each; median and p95 are the median of the five runs.

| scenario | before clipping | after clipping |
| --- | --- | --- |
| `log-10000` median | 20.664 ms | 1.405 ms |
| `log-10000` p95 | 33.705 ms | 2.713 ms |
| `table-200` median | 0.691 ms | 0.437 ms |
| `table-200` p95 | 1.529 ms | 0.470 ms |

"Before" is main 7401dc8 with `tui.text` decoding every code point of every
run, including rows outside the grid. "After" is the same tree with `tui.text`
returning before decoding when the row is off-screen and stopping at the right
edge. Both scenarios sit under the 16 ms frame budget after the change; the
log frame was 1.3x the budget at the median and 2.1x at p95 before it.
