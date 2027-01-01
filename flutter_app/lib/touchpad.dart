import 'dart:async';
import 'dart:math';
import 'package:flutter/gestures.dart';
import 'package:flutter/widgets.dart';

enum MouseButton { left, right, middle }

/// Turns touches into mouse input, the way a laptop's touchpad does.
///
/// One finger moves, a tap clicks, and tapping then holding drags. Two fingers scroll or
/// pinch; tapping with two is a right click, with three a middle click. A mouse, or a
/// computer's own touchpad, is passed on as it is.
class Touchpad extends StatefulWidget {
  const Touchpad({
    super.key,
    required this.onMove,
    required this.onScroll,
    required this.onWheel,
    required this.onButton,
    required this.onZoom,
  });

  /// In logical pixels, with the speed-dependent factor already applied.
  final ValueChanged<Offset> onMove;

  /// How far two fingers moved, in logical pixels.
  final ValueChanged<Offset> onScroll;

  /// The wheel of a real mouse turned; down and right are positive, in logical pixels.
  final ValueChanged<Offset> onWheel;
  final void Function(MouseButton button, bool down) onButton;

  /// Two fingers changed their distance by [scale] and their middle from one place to another.
  final void Function(double scale, Offset from, Offset to) onZoom;

  @override
  State<Touchpad> createState() => _TouchpadState();
}

enum _Pair { undecided, scroll, zoom }

class _TouchpadState extends State<Touchpad> {
  static const _slop = 8.0, _pinchSlop = 24.0;
  static const _tapTime = Duration(milliseconds: 300);
  // A tap presses at once and lets go after this, unless the finger returns to drag.
  static const _dragWindow = Duration(milliseconds: 160);

  final Map<int, Offset> _fingers = {};
  Offset _start = Offset.zero;
  int _most = 0; // fingers in this touch
  bool _moved = false;
  bool _long = false;
  bool _held = false; // the left button
  bool _rightHeld = false;
  bool _middleHeld = false;
  bool _again = false; // the finger returned while it was held
  Timer? _longTimer, _releaseTimer;
  Duration _time = Duration.zero;
  _Pair _pair = _Pair.undecided;
  Offset _pairStart = Offset.zero, _middle = Offset.zero;
  double _spreadStart = 0, _spread = 0;
  Offset _panned = Offset.zero;

  void _left(bool down) {
    if (down == _held) return;
    _held = down;
    widget.onButton(MouseButton.left, down);
  }

  void _right(bool down) {
    if (down == _rightHeld) return;
    _rightHeld = down;
    widget.onButton(MouseButton.right, down);
  }

  void _middleButton(bool down) {
    if (down == _middleHeld) return;
    _middleHeld = down;
    widget.onButton(MouseButton.middle, down);
  }

  /// A real mouse presses and lets go exactly when its buttons do.
  void _syncButtons(int buttons) {
    _releaseTimer?.cancel();
    _left(buttons & kPrimaryButton != 0);
    _right(buttons & kSecondaryMouseButton != 0);
    _middleButton(buttons & kMiddleMouseButton != 0);
  }

  void _click(MouseButton button) {
    widget.onButton(button, true);
    widget.onButton(button, false);
  }

  void _signal(PointerSignalEvent event) {
    if (event is PointerScrollEvent && event.scrollDelta != Offset.zero) {
      widget.onWheel(event.scrollDelta);
    }
  }

  void _hover(PointerHoverEvent event) {
    if (event.kind == PointerDeviceKind.mouse && event.localDelta != Offset.zero) {
      widget.onMove(event.localDelta);
    }
  }

  // The touchpad of a computer reports what two fingers do, not where they are.
  void _panStart(PointerPanZoomStartEvent event) {
    _pair = _Pair.undecided;
    _panned = Offset.zero;
    _spread = 1;
  }

  void _panMove(PointerPanZoomUpdateEvent event) {
    _panned += event.localPanDelta; // its localPan wrongly includes this widget's position
    if (_pair == _Pair.undecided) {
      if ((event.scale - 1).abs() > 0.08) {
        _pair = _Pair.zoom;
      } else if (_panned.distance > _slop) {
        _pair = _Pair.scroll;
        widget.onScroll(_panned);
      }
    } else if (_pair == _Pair.scroll) {
      widget.onScroll(event.localPanDelta);
    } else if (event.scale > 0) {
      widget.onZoom(event.scale / _spread, event.localPosition, event.localPosition);
      _spread = event.scale;
    }
  }

  void _down(PointerDownEvent event) {
    if (event.kind == PointerDeviceKind.mouse) return _syncButtons(event.buttons);
    if (_fingers.isEmpty) {
      _most = 0;
      _moved = _long = false;
      _again = _held;
      _releaseTimer?.cancel();
      _longTimer?.cancel();
      _longTimer = Timer(_tapTime, () => _long = true);
      _start = event.localPosition;
      _time = event.timeStamp;
    }
    _fingers[event.pointer] = event.localPosition;
    _most = max(_most, _fingers.length);
    if (_fingers.length > 1) {
      _left(false); // not a drag after all
      _again = false;
    }
    _startPair();
  }

  void _startPair() {
    if (_fingers.length != 2) return;
    final [a, b] = _fingers.values.toList();
    _pair = _Pair.undecided;
    _pairStart = _middle = (a + b) / 2;
    _spreadStart = _spread = (a - b).distance;
  }

  void _move(PointerMoveEvent event) {
    if (event.kind == PointerDeviceKind.mouse) {
      if (event.localDelta != Offset.zero) widget.onMove(event.localDelta);
      return _syncButtons(event.buttons);
    }
    if (!_fingers.containsKey(event.pointer)) return;
    final before = _fingers[event.pointer]!;
    _fingers[event.pointer] = event.localPosition;
    if (_fingers.length == 1 && _most == 1) {
      if (!_moved && (event.localPosition - _start).distance < _slop) return;
      final delta = event.localPosition - before;
      final ms = (event.timeStamp - _time).inMicroseconds / 1000;
      _time = event.timeStamp;
      // Slow movement aims, fast movement crosses the screen.
      final speed = _moved && ms > 0 ? (0.5 + delta.distance / ms).clamp(0.5, 2.0) : 1.0;
      _moved = true;
      widget.onMove(delta * speed);
    } else if (_fingers.length == 2 && _most == 2) {
      final [a, b] = _fingers.values.toList();
      final middle = (a + b) / 2, spread = (a - b).distance;
      if (_pair == _Pair.undecided) {
        if ((spread - _spreadStart).abs() > _pinchSlop) {
          _pair = _Pair.zoom;
        } else if ((middle - _pairStart).distance > _slop) {
          _pair = _Pair.scroll;
        } else {
          return;
        }
        _moved = true;
      } else if (_pair == _Pair.scroll) {
        widget.onScroll(middle - _middle);
      } else if (_spread > 1 && spread > 1) {
        widget.onZoom(spread / _spread, _middle, middle);
      }
      _middle = middle;
      _spread = spread;
    }
  }

  void _up(PointerEvent event) {
    if (event.kind == PointerDeviceKind.mouse) return _syncButtons(0);
    if (_fingers.remove(event.pointer) == null || _fingers.isNotEmpty) return;
    _longTimer?.cancel();
    final tap = !_moved && !_long && event is PointerUpEvent;
    if (!tap || _most > 1) _left(false);
    if (!tap) return;
    if (_most == 1) {
      if (_again) _left(false); // the second click of a double click
      _left(true);
      _releaseTimer = Timer(_dragWindow, () => _left(false));
    } else if (_most == 2) {
      _click(MouseButton.right);
    } else if (_most == 3) {
      _click(MouseButton.middle);
    }
  }

  @override
  void dispose() {
    _longTimer?.cancel();
    _releaseTimer?.cancel();
    _left(false);
    _right(false);
    _middleButton(false);
    super.dispose();
  }

  @override
  Widget build(BuildContext context) => MouseRegion(
    cursor: SystemMouseCursors.none, // the picture shows the PC's
    child: Listener(
      behavior: HitTestBehavior.opaque,
      onPointerDown: _down,
      onPointerMove: _move,
      onPointerUp: _up,
      onPointerCancel: _up,
      onPointerHover: _hover,
      onPointerSignal: _signal,
      onPointerPanZoomStart: _panStart,
      onPointerPanZoomUpdate: _panMove,
    ),
  );
}
