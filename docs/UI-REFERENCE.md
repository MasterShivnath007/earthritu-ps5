# Interface reference: ps5-homebrew-ui

The interface of Nimbus follows the craft rules and the component vocabulary of

- **https://github.com/LedyBacer/ps5-homebrew-ui** — *Console-grade user
  interfaces for PS5 homebrew, drawn with OpenGL.* 21 designs, 30 themes, 99
  reusable components, springs for every movement, an SDF renderer and a sound
  kit, built on `ps5-native-app-boilerplate` and `ps5-opengl` — the same
  foundation this title uses.

It is the first place to look when a screen here needs a new control, a dialog,
a menu, a carousel or a theme, and its `docs/CRAFT.md` is the checklist this
project applies:

- Lay out on the 1920 x 1080 virtual canvas; never in real pixels.
- Keep focusable content inside a 96 px safe area.
- Body text 24–28 virtual px, nothing readable below 20, small caps labels
  15–18.
- Exactly one visible focus, findable in under a second; colour alone is not
  enough.
- Every screen shows the controller hints, and they follow the context.
- Nothing teleports: positions and sizes chase targets with springs (focus
  120–200 ms), panels take 250–350 ms, entrances stagger.
- The focus highlight is a single object that glides between items
  (`ui::SpringRect`), not a fill drawn on each item.

## Using it from this project

The kit and Nimbus share the same runtime and linker layout, so a component can
be brought over directly:

1. Copy the component's `.cpp/.hpp` from `src/ui/components/` (and the
   `core/tween.hpp`, `ui/motion.hpp` helpers) into `src/`.
2. Bake its fonts with `tools/font-baker` or point it at the fonts already
   loaded by `gfx::Ui`.
3. Drive it from `App::update` with the same `platform::Input` the rest of the
   app uses; the kit's focus model maps one-to-one onto D-pad and Cross.

The immediate adoptions here: the 1.5x TV type scale, the safe area, the
measured/centred hint row, the gliding settings highlight and D-pad key repeat.
