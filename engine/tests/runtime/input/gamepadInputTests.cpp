#include "../../testHarness.h"
#include "engine/runtime/input/gamepadInput.h"
#include "engine/runtime/input/input.h"

#include <glm/glm/geometric.hpp>

#include <cmath>
#include <string>

using namespace sfs;

// Pads fed by hand, without SDL (update() reads real devices only).
int main()
{
  TEST("an empty slot should read as untouched")
  {
    GamepadInput pads;
    CHECK(pads.count() == 0u);
    CHECK(!pads.current().connected());
    CHECK(!pads.current().buttonHeld(GamepadButton::South));
    CHECK(pads.current().leftStick() == glm::vec2(0.0f));
    CHECK(!pads[GamepadInput::MAX_GAMEPADS].connected());
  }

  TEST("pads should take the first free slot and keep it until unplugged")
  {
    GamepadInput pads;
    CHECK(pads.attach(nullptr, 10, "Pad A") == 0);
    CHECK(pads.attach(nullptr, 11, "Pad B") == 1);
    CHECK(pads.count() == 2u);
    CHECK(pads[1].name() == "Pad B");

    pads.remove(10);
    CHECK(!pads[0].connected());
    CHECK(pads[1].sdlId() == 11);
    CHECK(pads.attach(nullptr, 12, "Pad C") == 0);

    CHECK(pads.attach(nullptr, 13, "Pad D") == 2);
    CHECK(pads.attach(nullptr, 14, "Pad E") == 3);
    CHECK(pads.attach(nullptr, 15, "Pad F") == -1);
  }

  TEST("a press event should count as pressed even if let go before polling")
  {
    GamepadInput pads;
    pads.attach(nullptr, 3, "Pad");
    pads.beginFrame();
    pads.pressButton(3, GamepadButton::South);
    CHECK(pads[0].buttonPressed(GamepadButton::South));
    CHECK(!pads[0].buttonHeld(GamepadButton::South));
    CHECK(!pads[0].buttonPressed(GamepadButton::East));

    pads.beginFrame();
    CHECK(!pads[0].buttonPressed(GamepadButton::South));
  }

  TEST("held state should give pressed and released on the frames it changes")
  {
    GamepadInput pads;
    pads.attach(nullptr, 1, "Pad");
    Gamepad& pad = pads.pad(0);

    pads.beginFrame();
    pad.setButton(GamepadButton::RightShoulder, true);
    CHECK(pad.buttonPressed(GamepadButton::RightShoulder));
    CHECK(pad.buttonHeld(GamepadButton::RightShoulder));

    pads.beginFrame();
    CHECK(!pad.buttonPressed(GamepadButton::RightShoulder));
    CHECK(pad.buttonHeld(GamepadButton::RightShoulder));

    pads.beginFrame();
    pad.setButton(GamepadButton::RightShoulder, false);
    CHECK(pad.buttonReleased(GamepadButton::RightShoulder));
    pads.beginFrame();
    CHECK(!pad.buttonReleased(GamepadButton::RightShoulder));
  }

  TEST("a stick inside the dead zone should read as centred")
  {
    Gamepad pad;
    pad.setDevice(nullptr, 1, "Pad", true);
    pad.setAxis(GamepadAxis::LeftX, 0.1f);
    pad.setAxis(GamepadAxis::LeftY, -0.05f);
    CHECK(pad.leftStick() == glm::vec2(0.0f));
  }

  TEST("a stick should read +y up, scaled from the dead zone's edge")
  {
    Gamepad pad;
    pad.setDevice(nullptr, 1, "Pad", true);
    pad.setDeadZone(0.2f, 1.0f);
    // Pads report up as -y.
    pad.setAxis(GamepadAxis::RightY, -0.6f);
    const glm::vec2 stick = pad.rightStick();
    CHECK(stick.x == 0.0f);
    CHECK(std::abs(stick.y - 0.5f) < 1e-5f);

    // Past the outer edge, full length and never more.
    pad.setAxis(GamepadAxis::RightX, 1.0f);
    pad.setAxis(GamepadAxis::RightY, -1.0f);
    CHECK(std::abs(glm::length(pad.rightStick()) - 1.0f) < 1e-5f);
  }

  TEST("triggers should read 0 to 1")
  {
    Gamepad pad;
    pad.setDevice(nullptr, 1, "Pad", true);
    pad.setAxis(GamepadAxis::LeftTrigger, 0.75f);
    CHECK(pad.leftTrigger() == 0.75f);
    CHECK(pad.rightTrigger() == 0.0f);
  }

  TEST("current() should follow the pad pressed last")
  {
    GamepadInput pads;
    pads.attach(nullptr, 20, "One");
    pads.attach(nullptr, 21, "Two");
    CHECK(pads.current().sdlId() == 20);

    pads.beginFrame();
    pads.pressButton(21, GamepadButton::Start);
    CHECK(pads.current().sdlId() == 21);

    pads.remove(21);
    CHECK(pads.current().sdlId() == 20);
    pads.remove(20);
    CHECK(!pads.current().connected());
  }

  TEST("Input::gamepad() should be the current pad")
  {
    Input input;
    CHECK(!input.gamepad().connected());
    input.gamepads().attach(nullptr, 5, "Pad");
    CHECK(input.gamepad().connected());
    CHECK(input.gamepad().name() == "Pad");
  }

  TEST("buttons and axes out of range should be ignored")
  {
    Gamepad pad;
    pad.setDevice(nullptr, 1, "Pad", true);
    pad.setButton(static_cast<GamepadButton>(-1), true);
    pad.setButton(static_cast<GamepadButton>(Gamepad::BUTTON_COUNT), true);
    pad.pressButton(static_cast<GamepadButton>(99));
    pad.setAxis(static_cast<GamepadAxis>(-1), 1.0f);
    CHECK(!pad.touched());
    CHECK(!pad.buttonHeld(static_cast<GamepadButton>(99)));
  }

  TEST("a name longer than the slot keeps should be cut, not overflow")
  {
    Gamepad pad;
    const std::string longName(200, 'x');
    pad.setDevice(nullptr, 1, longName, true);
    CHECK(pad.name().size() == 63u);
  }

  return testing::report("gamepadInputTests");
}
