#include "input_protocol.h"
#include <cassert>
#include <cstdio>
#include <thread>

using namespace InputProtocol;

int main() {
    uint8_t wire[packetSize];
    State state, copy;
    state.stream = 0x80000001u;
    state.sequence = 7;
    state.x = -5;
    state.y = 123456;
    state.wheelX = -120;
    state.wheelY = 40;
    state.changes = 9;
    state.recent = {1, 0, 3, 2, 5, 4, 1, 0};
    state.hasPad = true;
    state.pad = {0xf3ff, 10, 255, -32768, 32767, -1, 1};
    encode(state, wire);
    assert(decode(wire, sizeof(wire), copy));
    assert(copy.stream == state.stream && copy.sequence == 7 && copy.x == -5 && copy.y == 123456);
    assert(copy.wheelX == -120 && copy.wheelY == 40 && copy.changes == 9 && copy.recent == state.recent);
    assert(copy.hasPad && copy.pad == state.pad);
    assert(!decode(wire, sizeof(wire) - 1, copy));
    wire[28] = 6; // no such button
    assert(!decode(wire, sizeof(wire), copy));
    State none;
    encode(none, wire); // input always belongs to a stream
    assert(!decode(wire, sizeof(wire), copy));

    // A drag in which every other packet is lost, and the rest arrive twice.
    Sender sender;
    Receiver receiver;
    Receiver::Update update;
    int x = 0, wheel = 0, presses = 0;
    bool down = false;
    int number = 0;
    const auto send = [&](bool lost) {
        sender.take(wire);
        if (lost) return;
        assert(decode(wire, sizeof(wire), copy));
        assert(receiver.accept(copy, update));
        x += update.dx;
        wheel += update.wheelY;
        for (size_t i = 0; i < update.count; ++i) {
            assert(update.changes[i] >> 1 == int(Button::Left));
            assert(down != ((update.changes[i] & 1) != 0));
            down = !down;
            presses += down;
        }
        Receiver::Update repeated;
        assert(!receiver.accept(copy, repeated));
    };
    sender.begin(5);
    assert(!sender.due(Sender::Clock::now())); // nothing to say yet
    for (int i = 0; i < 20; ++i) {
        sender.button(Button::Left, true);
        send(++number % 2);
        sender.move(3, 0);
        sender.scroll(0, 10);
        send(++number % 2);
        sender.button(Button::Left, false);
        sender.button(Button::Left, false); // already up
        send(++number % 2);
    }
    send(false);
    assert(x == 60 && wheel == 200 && presses == 20 && !down);

    // More changes lost than a packet remembers still end in the right state.
    for (int i = 0; i < 9; ++i) {
        sender.button(Button::Left, true);
        sender.button(Button::Left, false);
    }
    sender.button(Button::Left, true);
    sender.take(wire);
    decode(wire, sizeof(wire), copy);
    assert(receiver.accept(copy, update) && update.count == history && update.changes[history - 1] == 1);

    // Held buttons and controllers are repeated for as long as they last; other input briefly.
    const auto later = Sender::Clock::now() + std::chrono::seconds(5);
    assert(sender.due(later));
    sender.button(Button::Left, false);
    assert(sender.due(Sender::Clock::now() + std::chrono::milliseconds(50)) && !sender.due(later));
    sender.pad(true, {});
    assert(sender.due(later));

    // A new stream starts from zero and keeps the controller; the old stream's packets are late.
    sender.take(wire);
    State late;
    decode(wire, sizeof(wire), late);
    sender.move(100, 0);
    sender.begin(6);
    sender.move(1, 2);
    sender.take(wire);
    decode(wire, sizeof(wire), copy);
    assert(copy.hasPad);
    assert(receiver.accept(copy, update) && update.restarted && update.dx == 1 && update.dy == 2 && !update.count);
    assert(!receiver.accept(late, update));
    // A server that first hears of a stream in progress repeats none of its past.
    sender.button(Button::Left, true);
    sender.button(Button::Left, false);
    for (int i = 0; i < 20; ++i) sender.take(wire);
    decode(wire, sizeof(wire), copy);
    Receiver joining;
    assert(joining.accept(copy, update) && update.restarted && !update.dx && !update.dy && !update.count);
    sender.move(4, 0);
    sender.take(wire);
    decode(wire, sizeof(wire), copy);
    assert(joining.accept(copy, update) && update.dx == 4 && !update.count);
    // While remote control is off nothing counts, and nothing is made up for afterwards.
    joining.rebase();
    sender.move(500, 0);
    sender.button(Button::Left, true);
    sender.button(Button::Left, false);
    sender.take(wire);
    decode(wire, sizeof(wire), copy);
    assert(joining.accept(copy, update) && !update.dx && !update.count);
    sender.move(7, 0);
    sender.take(wire);
    decode(wire, sizeof(wire), copy);
    assert(joining.accept(copy, update) && update.dx == 7 && !update.count);
    sender.begin(0); // stopped
    assert(!sender.due(Sender::Clock::now()));
    std::puts("input protocol passed");
}
