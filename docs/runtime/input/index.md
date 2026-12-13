# Input

A game object reads the player's keyboard, mouse and gamepads in
`onProcessInput(const sfs::Input& input)`, once a frame before the updates.
The game loop fills the frame's `Input` from the platform's events: a press
shorter than a frame still counts, and the state is read once all the frame's
events are in. In the editor the game gets input only while its viewport has
focus; a [headless run](../headless/index.md) has none.

| Call | What it gives |
| --- | --- |
| `input.keyboard()` | Keys by where they are: `keyHeld(sfs::Key::W)`, `keyPressed`, `keyReleased` |
| `input.mouse()` | The pointer in the view's pixels, its buttons, the wheel and drags (see [Game scripts](../../editor/scripting/index.md#the-mouse)) |
| `input.gamepad()` | The gamepad used last (below) |
| `input.gamepads()` | Every gamepad plugged in, by slot |

Keys several objects want are shared out by
[input contexts](../game-and-scenes/index.md#input-contexts).

## Gamepads

```cpp
void Player::onProcessInput(const sfs::Input& input)
{
  const sfs::Gamepad& pad = input.gamepad();

  m_move = pad.leftStick();          // -1..1 each way, +y up, dead zone taken out
  m_aim = pad.rightStick();
  m_firing = pad.rightTrigger() > 0.5f;

  if (pad.buttonPressed(sfs::GamepadButton::South))
    m_dodge = true;

  if (pad.buttonPressed(sfs::GamepadButton::Start))
    m_pause = !m_pause;
}
```

Buttons are named by where they are, as Unity's Input System names them, so a
binding means the same on every make of pad:

| `GamepadButton` | Xbox | PlayStation | Nintendo |
| --- | --- | --- | --- |
| `South` | A | Cross | B |
| `East` | B | Circle | A |
| `West` | X | Square | Y |
| `North` | Y | Triangle | X |

The rest are `Back`, `Guide`, `Start`, `LeftStick` and `RightStick` (pressing
the sticks in), `LeftShoulder`, `RightShoulder`, the four `DPad...`
directions, `Misc` (a share or capture button), `Paddle1` to `Paddle4` and
`Touchpad`.

| `Gamepad` | |
| --- | --- |
| `connected()` | Whether a pad is in this slot. An empty slot reads as untouched, so code needn't check first. |
| `buttonHeld(b)`, `buttonPressed(b)`, `buttonReleased(b)` | As the keyboard's: held now, went down this frame, came up this frame |
| `leftStick()`, `rightStick()` | The sticks: each axis -1 to 1, +x right and +y up (away from the player), never longer than 1 |
| `leftTrigger()`, `rightTrigger()` | 0 let go to 1 pulled all the way |
| `name()` | The pad's name, as its driver gives it |
| `rumble(low, high, seconds)` | Shakes it: the heavy and the light motor, each 0 to 1, for a while (a pad without motors ignores it) |

The sticks have a **radial dead zone**, as Unity's does: within the inner
radius (0.125 of full travel) a stick reads as centred, past the outer one
(0.925) as all the way, and between the two its length is rescaled to run
smoothly from 0 to 1, keeping its direction. `Gamepad::setDeadZone(inner,
outer)` changes it for one pad; `GamepadInput::setDeadZone` for all.

### Several pads

Up to four pads are kept, each in the slot it took when it was plugged in
(the first free one), until it's unplugged: player two stays player two
however the others come and go. `input.gamepads()[1]` is slot 2's pad;
`count()` says how many are plugged in. `input.gamepad()` is
`gamepads().current()`: the pad last used (a button pressed or a stick or
trigger moved), or the first plugged in until one is, which is the one a game
for one player reads. Plugging a pad in or out is logged.

### How it works

`Game` starts SDL's game controller support as it starts (not in a headless
run), so pads plugged in already arrive as "added" events. Each frame the
input pump takes their press events (a tap shorter than a frame still reads
as pressed), then reads each connected pad's buttons and axes once, from SDL's
mapping of the pad to this standard layout. The pads' state is a few fixed
arrays, about 0.7 KB for all four slots, held in the frame's `Input`, so a
frame reads about 27 values from SDL per pad plugged in and allocates nothing.
