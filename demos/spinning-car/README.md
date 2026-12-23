# spinning-car

A spinning 2026 F1 car drawn in the terminal, sixty frames a second, on
[bell](https://github.com/Unanimous-Inc/bell). Nothing in the frame loop
allocates; every buffer is made once, backfaces are culled, each quad is two
spans, silhouette cells alone are supersampled 2x2, and the terminal is written
through bell's diffing buffer, so a frame sends only the cells that changed.

## Run it

bell is a Tandem package in its own repository, cloned **beside** tandem:

```
Unanimous-Inc/
  tandem/
    demos/spinning-car/   this package
  bell/
    src/main.tdm
```

```
bin/tandem run demos/spinning-car
```

| key | what it does |
| --- | --- |
| `space` | pause and resume the spin |
| `left` / `right` | spin slower or faster |
| `up` / `down` | raise or lower the camera |
| `c` | cycle the three liveries |
| `r` | reset the spin and the camera |
| `q` | leave, restoring the terminal |

The top band names the team and the livery; the bottom band shows the speed,
the gear, and in the corner the frame time and bytes of the last frame, measured
rather than claimed. The window's size is the frame's size: resizing rebuilds
the buffers at the new size.

## Measure it

```
bin/tandem run demos/spinning-car --bench --frames 600 --cols 80 --rows 24
```

prints one JSON line — mean, median and worst milliseconds per frame, frames per
second, and bytes per frame — using the same renderer and the same diffing
writer as the loop, with no terminal attached. `--dump` prints one frame as
text, which is how a picture can be read in a log.

## The three files

| file | what lives there |
| --- | --- |
| `scene.tdm` | the model: `Part`, `Mesh` (boxes, beams, tubes, wheels, and the vertex normals), the scene objects and the livery |
| `render.tdm` | the renderer: the camera, the z-buffer, span rasterising, edge supersampling, the palette, the floor and the HUD |
| `main.tdm` | the host: bell's `App`, the keys, the resize, and the `--bench` and `--dump` modes |

`render.tdm` draws into a `Surface` — one `put(x, y, glyph, fg, bg)` per cell.
`main.tdm` implements it by forwarding to bell's `Buffer.put`; the case suite
implements it with a plain grid, which is how
`tests/cases/2150-spinning-car-frames.tdm` hashes three frames in CI without a
terminal or a copy of bell.

## The tour

The demo is also a language specification in motion. Every construct it had
before is still in it:

- an abstract `SceneObject` with `protected` state and two subclasses
  (`ContactShadow`, `RaceCar`), and `super.describe()`
- an `interface` (`Surface`, `Livery`) satisfied by a class and by object
  literals
- a generic class (`Grid<T>`), a generic function with a constraint (`clamp<T extends number>`)
- `static` members, accessors (`get label`, `get triangles`), private and
  protected members
- generator methods with `yield*` (`Mesh.quads`)
- an async function driving an async generator with `for await` (`buildScene` / `assemble`)
- exceptions with `finally`, template literals, rest parameters with spread
  (`joined`), a union (`Team.number`), `any` and `unknown`, a nested class with
  `toString` (`Hud.bar`), and the checked manual-memory API (`ManualCell`)

What changed: the old frame loop was an async generator driven by `for await`;
the loop is bell's now, so the async generator moved to building the scene,
which is where the construct still has work to do. The 3x5 pixel font that
painted wordmarks on the turntable is gone — the floor is a screen-space
gradient and the words moved to the HUD.

## Updating the golden frames

`tests/cases/2150-spinning-car-frames.tdm` pins the SHA-256 of three 80x24
frames and one 180x60 frame, over glyphs and colours both. A rendering change
moves them; update the four hex strings in that case in the same commit, and
leave the assertions around them alone — they are what stops a golden from
quietly becoming a blank screen.
