import 'dart:async';
import 'dart:convert';
import 'dart:math';
import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'touchpad.dart';

/// A PC window or display the server offers for watching.
class PcWindow {
  const PcWindow({
    required this.id,
    required this.kind,
    required this.app,
    required this.title,
    required this.minimized,
    this.width = 0,
    this.height = 0,
  });
  final int id;
  final int kind; // 0 window, 1 display
  final String app;
  final String title;
  final bool minimized;
  final int width, height;
  bool get isDisplay => kind == 1;
  bool sameSource(PcWindow? other) => other?.id == id && other?.kind == kind;

  static PcWindow? parse(Object? value) {
    if (value is! Map || value['id'] is! int) return null;
    final app = value['app']?.toString() ?? '';
    final title = value['title']?.toString() ?? '';
    return PcWindow(
      id: value['id'] as int,
      kind: value['kind'] == 1 ? 1 : 0,
      app: app,
      title: title.isEmpty ? app : title,
      minimized: value['minimized'] == true,
      width: value['width'] is int ? value['width'] as int : 0,
      height: value['height'] is int ? value['height'] as int : 0,
    );
  }
}

/// Phone audio shown and controlled from the viewer, so watching never means leaving it.
class ViewerAudio {
  const ViewerAudio({this.muted = false, this.micOn = false, this.micEnabled = false});
  final bool muted;
  final bool micOn;
  final bool micEnabled;
  @override
  bool operator ==(Object other) =>
      other is ViewerAudio &&
      other.muted == muted &&
      other.micOn == micOn &&
      other.micEnabled == micEnabled;
  @override
  int get hashCode => Object.hash(muted, micOn, micEnabled);
}

/// Measured once per second while watching.
class VideoStats {
  const VideoStats({this.fps = 0, this.megabits = 0, this.latencyMs = 0, this.recoveries = 0});
  final double fps, megabits;

  /// PC capture and encoding, one network trip, and decoding. The phone's screen adds up to
  /// two refreshes that cannot be measured here.
  final double latencyMs;
  final int recoveries;
  String get summary =>
      '${latencyMs.round()} ms · ${fps.round()} fps · ${megabits.toStringAsFixed(1)} Mbit/s'
      '${recoveries > 0 ? ' · $recoveries recovered' : ''}';
}

/// Watching PC windows: the window list, the selected stream and its texture.
class WindowViewState extends ChangeNotifier {
  WindowViewState(this.channel);
  final MethodChannel channel;

  static const opList = 0, opStart = 1, opStop = 2, opRaise = 4;
  static const qualities = {0: 'Data saver', 1: 'Smooth 720p', 2: 'Sharp 1080p'};

  List<PcWindow> windows = [];
  bool listLoaded = false;
  PcWindow? selected;
  int quality = 1;

  /// Most pictures per second, chosen separately for each quality.
  static const _usualFps = {0: 30, 1: 60, 2: 60};
  final Map<int, int> _fps = {..._usualFps};
  int get fps => _fps[quality]!;
  int _screenFps = 60;

  /// What this phone's screen can show.
  List<int> get fpsChoices => [
    for (final fps in const [30, 60, 90, 120])
      if (fps <= 60 || fps <= _screenFps + 2) fps,
  ];

  bool showStats = false;

  /// Holds the window on top on the PC while it is watched, so nothing covers or minimizes it.
  /// 0: off, 1: on top where it is, 2 + n: moved to display n.
  int keep = 0;
  List<(int, String)> get keepChoices => [
    (0, 'Off'),
    (1, 'On top, where it is'),
    for (final window in windows)
      if (window.isDisplay && window.id < 16) (2 + window.id, 'On top, on ${window.title}'),
  ];
  void setKeep(int value) {
    if (value == keep || value < 0 || value > 17) return;
    keep = value;
    _optionsChanged();
  }

  /// The PC the options belong to. Each one keeps its own.
  String serverName = '';
  String _server = '';
  Map<String, dynamic> _saved = {};

  /// Keeps every PC's options between app starts.
  void Function(String json)? onOptionsChanged;
  void restoreOptions(String json) {
    try {
      _saved = (jsonDecode(json) as Map<String, dynamic>)['servers'] as Map<String, dynamic>;
    } catch (_) {} // Damaged options fall back to the defaults.
  }

  /// Applies the options last chosen for this PC, or the defaults for a new one.
  void useServer(String id, String name) {
    _server = id;
    serverName = name;
    quality = 1;
    showStats = false;
    keep = 0;
    _fps.addAll(_usualFps);
    final data = _saved[id];
    if (data is! Map) return;
    if (qualities.containsKey(data['quality'])) quality = data['quality'] as int;
    showStats = data['stats'] == true;
    final kept = data['keep'];
    if (kept is int && kept >= 0 && kept <= 17) keep = kept;
    final fps = data['fps'];
    if (fps is! Map) return;
    for (final key in qualities.keys) {
      final value = fps['$key'];
      if (value is int && value >= 30 && value <= 120) _fps[key] = value;
    }
  }

  void _saveOptions() {
    if (_server.isEmpty) return;
    _saved[_server] = {
      'quality': quality,
      'fps': {for (final entry in _fps.entries) '${entry.key}': entry.value},
      'stats': showStats,
      'keep': keep,
    };
    onOptionsChanged?.call(jsonEncode({'servers': _saved}));
  }

  void toggleStats() {
    showStats = !showStats;
    _saveOptions();
    _notify();
  }

  void _optionsChanged() {
    _saveOptions();
    selected == null ? _notify() : _start();
  }

  // ---- Remote control ----

  /// "Allow remote control" is on at the PC.
  bool inputAllowed = false;

  /// Touches move the PC's mouse instead of the picture.
  bool touchpad = false;

  /// The name of the game controller connected to this phone.
  String? gamepad;

  /// Shows a short message; set by the page.
  void Function(String message)? onNotice;
  static const howToAllow =
      'On the PC, open AudioBridge, go to Devices and turn on "Allow remote control".';
  bool _inputOn = false;
  bool _active = true; // this app has the keyboard focus
  final Set<MouseButton> _pressed = {};
  String? _announced;

  /// On a computer the viewer stays visible while another program is used. Whatever the mouse
  /// and the controller do there is not meant for the PC.
  void setActive(bool active) {
    if (active == _active) return;
    _active = active;
    _updateInput();
  }

  void setInputAllowed(bool allowed) {
    if (allowed == inputAllowed) return;
    inputAllowed = allowed;
    if (!allowed && touchpad) {
      touchpad = false;
      if (_open) onNotice?.call('Remote control was turned off on the PC.');
    }
    _updateInput();
    _notify();
  }

  void setTouchpad(bool on) {
    touchpad = on && inputAllowed;
    _updateInput();
    _notify();
  }

  /// `onGamepad`: a controller was connected to this phone, or null when it is gone.
  void receiveGamepad(String? name) {
    gamepad = name;
    if (name == null) _announced = null;
    _updateInput();
    _notify();
  }

  void _updateInput() {
    final ready = _open && _foreground && selected != null;
    final on = ready && _active && inputAllowed && (touchpad || gamepad != null);
    if (on != _inputOn) {
      if (!on) {
        // Nothing can let go of a button once input is off.
        for (final button in _pressed) {
          _mouse(2, button.index, 0);
        }
        _pressed.clear();
        _pendingMove = _pendingScroll = Offset.zero;
      }
      _inputOn = on;
      channel.invokeMethod<void>('videoInput', {'on': on}).catchError((Object _) {});
    }
    // Once per controller and answer, and not before there is something to control.
    final name = gamepad;
    if (!ready || name == null || _announced == '$inputAllowed $name') return;
    _announced = '$inputAllowed $name';
    onNotice?.call(
      inputAllowed ? '$name is connected to the PC.' : 'To use $name on the PC: $howToAllow',
    );
  }

  Offset _pendingMove = Offset.zero, _pendingScroll = Offset.zero;
  bool _flushing = false;

  /// In PC pixels.
  void moveMouse(Offset delta) {
    _pendingMove += delta;
    _flushSoon();
  }

  /// In wheel units, 120 per notch; right and up are positive.
  void scrollMouse(Offset delta) {
    _pendingScroll += delta;
    _flushSoon();
  }

  void pressMouse(MouseButton button, bool down) {
    _flushMouse(); // The click belongs where the pointer has moved to.
    if (!_inputOn) return;
    down ? _pressed.add(button) : _pressed.remove(button);
    _mouse(2, button.index, down ? 1 : 0);
  }

  // Touch events arrive several at a time; together they make one packet.
  void _flushSoon() {
    if (_flushing) return;
    _flushing = true;
    scheduleMicrotask(() {
      _flushing = false;
      _flushMouse();
    });
  }

  void _flushMouse() {
    for (final (kind, pending) in [(0, _pendingMove), (1, _pendingScroll)]) {
      final x = pending.dx.truncate(), y = pending.dy.truncate();
      if (x == 0 && y == 0) continue;
      _mouse(kind, x, y);
      final rest = pending - Offset(x.toDouble(), y.toDouble());
      kind == 0 ? _pendingMove = rest : _pendingScroll = rest;
    }
  }

  void _mouse(int kind, int a, int b) {
    if (!_inputOn) return;
    channel
        .invokeMethod<void>('videoMouse', {'kind': kind, 'a': a, 'b': b})
        .catchError((Object _) {});
  }

  int? textureId;
  Size? pictureSize; // null until the selected stream has a picture
  String message = '';

  bool _videoUnavailable = false;
  bool _denied = false; // [message] says so

  /// The PC could make the picture move again by showing the window.
  bool canRaise = false;
  VideoStats? stats;
  bool get isOpen => _open;

  bool _open = false;
  bool _foreground = true;
  bool _disposed = false;
  int _stream = 0;
  // The app may start again within one connection, and the PC ignores numbers that go back.
  int _nextStream() {
    final now = DateTime.now().millisecondsSinceEpoch ~/ 1000 % 0x7fffffff;
    return _stream >= now ? _stream + 1 : now;
  }

  bool _paused = false; // minimized or covered: no new pictures are expected
  Timer? _statsTimer;
  int _quietSeconds = 0;
  int _rendered = 0, _bytes = 0;
  DateTime _measured = DateTime.now();
  Timer? _listTimer;
  Timer? _startTimer;
  int _list = -1;
  final Map<int, List<PcWindow>> _pages = {};

  Future<void> open() async {
    if (_open) return;
    _open = true;
    _foreground = _active = true;
    _videoUnavailable = _denied = false;
    touchpad = false;
    _announced = null;
    selected = null;
    pictureSize = null;
    message = '';
    listLoaded = false;
    windows = [];
    _pages.clear();
    _list = -1;
    _surface = null;
    textureId = null;
    _listTimer = Timer.periodic(const Duration(seconds: 3), (_) => refresh());
    _statsTimer = Timer.periodic(const Duration(seconds: 1), (_) => _measure());
    refresh();
    try {
      _screenFps = await channel.invokeMethod<int>('videoMaxFps') ?? 60;
    } catch (_) {}
    if (!_open) return;
    try {
      final id = await channel.invokeMethod<int>('videoOpen');
      if (!_open) return;
      textureId = id;
      _attachSurface();
    } catch (_) {
      if (!_open) return;
      _videoUnavailable = true;
      message = 'This device cannot show video.';
    }
    _notify();
  }

  Future<void> close() async {
    if (!_open) return;
    _open = false;
    _listTimer?.cancel();
    _startTimer?.cancel();
    _statsTimer?.cancel();
    _request(opStop);
    selected = null;
    _updateInput();
    gamepad = null;
    pictureSize = null;
    textureId = null;
    try {
      await channel.invokeMethod('videoClose');
    } catch (_) {}
  }

  void refresh() {
    if (_open && _foreground) _request(opList);
  }

  void select(PcWindow window) {
    if (_videoUnavailable) return;
    selected = window;
    _start();
  }

  /// Back to the list, ending the current stream.
  void deselect() {
    _startTimer?.cancel();
    if (selected != null) _request(opStop);
    _setScreenRate(0);
    selected = null;
    _updateInput();
    pictureSize = null;
    message = '';
    refresh();
    _notify();
  }

  /// Restores the window or brings it to the front on the PC.
  void raise() {
    if (selected != null) _request(opRaise);
  }

  void setQuality(int value) {
    if (!qualities.containsKey(value) || value == quality) return;
    quality = value;
    _optionsChanged();
  }

  void setFps(int value) {
    if (!fpsChoices.contains(value) || value == fps) return;
    _fps[quality] = value;
    _optionsChanged();
  }

  /// Moves to the next (or previous) window in the list, wrapping around.
  void step(int direction) {
    // Minimized windows would open on the PC in passing, so they are only picked by name.
    final choices = [
      for (final window in windows)
        if (!window.minimized || window.sameSource(selected)) window,
    ];
    if (choices.isEmpty) return;
    final index = choices.indexWhere((w) => w.sameSource(selected));
    final next = choices[index < 0 ? 0 : (index + direction) % choices.length];
    if (!next.sameSource(selected)) select(next);
  }

  /// Ready to watch first, minimized last. Windows otherwise keep their place: the PC lists
  /// the most recently used first, which would move them around under the user's finger.
  List<PcWindow> _ordered(List<PcWindow> latest) {
    final places = <(int, int), int>{
      for (final (i, window) in windows.indexed) (window.kind, window.id): i,
    };
    int group(PcWindow w) =>
        w.minimized
            ? 2
            : w.isDisplay
            ? 1
            : 0;
    final entries = [
      for (final (i, window) in latest.indexed)
        (group(window), places[(window.kind, window.id)] ?? windows.length + i, window),
    ];
    entries.sort((a, b) => a.$1 != b.$1 ? a.$1.compareTo(b.$1) : a.$2.compareTo(b.$2));
    return [for (final entry in entries) entry.$3];
  }

  /// No video is sent while the app is in the background; audio continues.
  void setForeground(bool foreground) {
    if (!_open || foreground == _foreground) return;
    _foreground = foreground;
    _updateInput();
    if (foreground) {
      refresh();
      if (selected != null) _start();
    } else {
      _startTimer?.cancel();
      if (selected != null) _request(opStop);
    }
  }

  void _start() {
    _stream = _nextStream();
    pictureSize = null;
    message = '';
    canRaise = false;
    stats = null;
    _paused = false;
    _quietSeconds = 0;
    _rendered = _bytes = 0;
    _setScreenRate(fps);
    _updateInput();
    var attempts = 0;
    void send() {
      final window = selected;
      if (window == null || !_open) return;
      _request(opStart, window: window);
    }

    send();
    _startTimer?.cancel();
    // Requests travel over UDP: repeat until a picture arrives. The PC treats repeats as
    // one request.
    _startTimer = Timer.periodic(const Duration(milliseconds: 1500), (timer) {
      if (pictureSize != null || !_open) {
        timer.cancel();
      } else if (_paused) {
        return; // The PC explained why there is no picture yet.
      } else if (++attempts >= 4) {
        timer.cancel();
        message = 'No picture arrived from the PC. Check the connection and try again.';
        _notify();
      } else {
        send();
      }
    });
    _notify();
  }

  /// Above 60 the phone's screen must be told to keep up; 0 lets it save power again.
  void _setScreenRate(int fps) {
    channel.invokeMethod<void>('videoFps', {'fps': fps}).catchError((Object _) {});
  }

  void _request(int op, {PcWindow? window}) {
    channel
        .invokeMethod<bool>('videoRequest', {
          'op': op,
          'quality': quality,
          'fps': fps,
          'keep': keep,
          'kind': window?.kind ?? 0,
          'source': window?.id ?? 0,
          'stream': _stream,
        })
        .catchError((Object _) => false);
  }

  Future<void> _measure() async {
    if (!_open || !_foreground || selected == null || pictureSize == null) return;
    final stream = _stream;
    final Map? data;
    try {
      data = await channel.invokeMethod<Map>('videoStats');
    } catch (_) {
      return;
    }
    if (data == null || !_open || stream != _stream) return;
    double number(String key) => (data![key] as num?)?.toDouble() ?? 0;
    final now = DateTime.now();
    final seconds = max(0.2, now.difference(_measured).inMilliseconds / 1000);
    final rendered = number('rendered').toInt(), bytes = number('bytes').toInt();
    final first = _rendered == 0 && _bytes == 0;
    if (!first) {
      stats = VideoStats(
        fps: max(0, rendered - _rendered) / seconds,
        megabits: max(0, bytes - _bytes) * 8 / seconds / 1e6,
        latencyMs: number('hostMs') + number('rttMs') / 2 + number('decodeMs'),
        recoveries: number('recoveries').toInt(),
      );
    }
    // Even a still picture is repeated, so silence means the stream broke.
    final stalled = !_paused && (rendered == _rendered || number('idleMs') > 2000);
    _quietSeconds = stalled ? _quietSeconds + 1 : 0;
    _rendered = rendered;
    _bytes = bytes;
    _measured = now;
    if (_quietSeconds >= 4) {
      _start();
    } else {
      _notify();
    }
  }

  /// `onVideoState`: window list pages and stream status from the PC.
  void receiveState(String json) {
    if (!_open) return;
    try {
      final data = jsonDecode(json) as Map<String, dynamic>;
      if (data['type'] == 'windows') {
        _receivePage(data);
      } else if (data['type'] == 'input') {
        final text = data['message']?.toString() ?? '';
        if (data['stream'] == _stream && text.isNotEmpty) onNotice?.call(text);
      } else if (data['type'] == 'state') {
        final state = data['state'];
        // Denials also answer list requests, which carry no meaningful stream.
        if (state != 'denied' && data['stream'] != _stream) return;
        _paused = state == 'minimized' || state == 'covered';
        canRaise = _paused;
        _denied = state == 'denied';
        if (_videoUnavailable) return;
        message = state == 'streaming' ? '' : data['message']?.toString() ?? '';
        if (state == 'ended') {
          _startTimer?.cancel();
          _setScreenRate(0);
          selected = null;
          _updateInput();
          pictureSize = null;
          refresh();
        } else if (state == 'error' || state == 'denied') {
          _startTimer?.cancel(); // The PC's reason stays on the screen.
          pictureSize = null;
        }
        _notify();
      }
    } catch (_) {}
  }

  void _receivePage(Map<String, dynamic> data) {
    final list = data['list'], page = data['page'], pages = data['pages'];
    if (list is! int || page is! int || pages is! int || data['windows'] is! List) return;
    if (list < _list) {
      // An older list still in flight, unless the PC app restarted its numbering.
      if (_list - list < 8) return;
    }
    if (list != _list) {
      _list = list;
      _pages.clear();
    }
    _pages[page] = [
      for (final item in data['windows'] as List)
        if (PcWindow.parse(item) case final window?) window,
    ];
    if (_pages.length < pages) return;
    windows = _ordered([for (var i = 0; i < pages; ++i) ...?_pages[i]]);
    listLoaded = true;
    if (_denied && selected == null) {
      _denied = false; // Admin was granted meanwhile.
      message = '';
    }
    for (final window in windows) {
      if (window.sameSource(selected)) selected = window; // follow title changes
    }
    _notify();
  }

  /// `onVideoFormat`: the first picture of a stream arrived, or its shape changed.
  void receiveFormat(String json) {
    if (!_open) return;
    try {
      final data = jsonDecode(json) as Map<String, dynamic>;
      if (data['stream'] != _stream) return;
      final width = data['sourceWidth'] as int, height = data['sourceHeight'] as int;
      if (width <= 0 || height <= 0) return;
      final encoded = (data['width'] as int, data['height'] as int);
      if (encoded != _surface) {
        _surface = encoded;
        _attachSurface();
      }
      pictureSize = Size(width.toDouble(), height.toDouble());
      _notify();
    } catch (_) {}
  }

  (int, int)? _surface;
  void _attachSurface() {
    final size = _surface;
    if (size == null || textureId == null) return; // open() attaches once the texture exists
    channel
        .invokeMethod('videoSurface', {'width': size.$1, 'height': size.$2})
        .catchError((Object _) => null);
  }

  void _notify() {
    if (!_disposed) notifyListeners();
  }

  @override
  void dispose() {
    _disposed = true;
    _listTimer?.cancel();
    _startTimer?.cancel();
    _statsTimer?.cancel();
    super.dispose();
  }
}

class WindowViewPage extends StatefulWidget {
  const WindowViewPage({
    super.key,
    required this.view,
    this.audio,
    this.onToggleMute,
    this.onToggleMic,
  });
  final WindowViewState view;
  final ValueListenable<ViewerAudio>? audio;
  final VoidCallback? onToggleMute;
  final VoidCallback? onToggleMic;

  @override
  State<WindowViewPage> createState() => _WindowViewPageState();
}

class _WindowViewPageState extends State<WindowViewPage> with WidgetsBindingObserver {
  final TransformationController _zoom = TransformationController();
  bool _controls = true;
  bool _immersive = false;
  bool _fullscreen = false;
  PcWindow? _shown;
  String _bar = ''; // sources in the window bar, in order
  bool? _wide;

  WindowViewState get _view => widget.view;
  bool get _isMobile =>
      defaultTargetPlatform == TargetPlatform.android ||
      defaultTargetPlatform == TargetPlatform.iOS;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    HardwareKeyboard.instance.addHandler(_key);
    WidgetsBinding.instance.addPostFrameCallback((_) => didChangeMetrics());
    _view.addListener(_changed);
    _view.onNotice = _showNotice;
    _view.open();
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    HardwareKeyboard.instance.removeHandler(_key);
    _view.removeListener(_changed);
    _view.onNotice = null;
    _view.close();
    _zoom.dispose();
    if (_isMobile) {
      SystemChrome.setEnabledSystemUIMode(SystemUiMode.edgeToEdge);
      if (_fullscreen) SystemChrome.setPreferredOrientations([]);
    }
    super.dispose();
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    switch (state) {
      case AppLifecycleState.resumed:
        _view.setForeground(true);
        _view.setActive(true);
      case AppLifecycleState.inactive:
        // A computer shows the window on while another one has the focus.
        if (_isMobile) return;
        _view.setActive(false);
        _view.setForeground(true);
      case AppLifecycleState.hidden || AppLifecycleState.paused:
        _view.setForeground(false);
      case AppLifecycleState.detached:
        break;
    }
  }

  /// Escape leaves the full screen, as Back does on a phone.
  bool _key(KeyEvent event) {
    if (event is! KeyDownEvent || event.logicalKey != LogicalKeyboardKey.escape) return false;
    if (_controls && !_fullscreen || ModalRoute.of(context)?.isCurrent != true) return false;
    _exitFullscreen();
    return true;
  }

  /// A zoom made for one screen shape would show some corner of the picture after rotating.
  @override
  void didChangeMetrics() {
    if (!mounted) return;
    final size = View.of(context).physicalSize;
    final wide = size.width > size.height;
    if (_wide != null && wide != _wide) {
      _zoom.value = Matrix4.identity();
      _revealChip();
    }
    _wide = wide;
  }

  void _revealChip() => WidgetsBinding.instance.addPostFrameCallback((_) {
    final chip = _selectedChip.currentContext;
    if (chip != null) Scrollable.ensureVisible(chip, alignment: 0.5);
  });

  void _changed() {
    if (!mounted) return;
    final bar = _view.windows.map((w) => '${w.kind}-${w.id}').join(' ');
    if (bar != _bar) {
      _bar = bar;
      _revealChip();
    }
    setState(() {
      if (_view.selected == null) {
        _controls = true;
        _setFullscreen(false);
      }
      if (!(_view.selected?.sameSource(_shown) ?? _shown == null)) {
        _shown = _view.selected;
        _zoom.value = Matrix4.identity();
        _revealChip();
      }
    });
    _applySystemUi();
  }

  void _applySystemUi() {
    final immersive = !_controls;
    if (immersive == _immersive) return;
    _immersive = immersive;
    if (_isMobile) {
      SystemChrome.setEnabledSystemUIMode(
        immersive ? SystemUiMode.immersiveSticky : SystemUiMode.edgeToEdge,
      );
    }
  }

  void _toggleControls() {
    setState(() => _controls = !_controls);
    if (_controls) _revealChip(); // The bar is new and starts at its left end.
    _applySystemUi();
  }

  /// Turns the phone to suit the picture, even with auto-rotate off.
  void _setFullscreen(bool on) {
    if (on == _fullscreen) return;
    _fullscreen = on;
    if (!_isMobile) return;
    final size = _view.pictureSize;
    SystemChrome.setPreferredOrientations([
      if (on && size != null && size.width > size.height) ...[
        DeviceOrientation.landscapeLeft,
        DeviceOrientation.landscapeRight,
      ],
    ]);
  }

  void _enterFullscreen() {
    setState(() {
      _setFullscreen(true);
      _controls = false;
    });
    _applySystemUi();
  }

  void _exitFullscreen() {
    setState(() {
      _setFullscreen(false);
      _controls = true;
    });
    _revealChip();
    _applySystemUi();
  }

  /// Double tap: fill the screen, cropping the longer side, or fit again.
  void _toggleFill(Size screen) {
    final size = _view.pictureSize;
    if (size == null) return;
    if (_zoom.value.getMaxScaleOnAxis() > 1.01) {
      _zoom.value = Matrix4.identity();
      return;
    }
    final fit = min(screen.width / size.width, screen.height / size.height);
    final fill = max(screen.width / size.width, screen.height / size.height);
    // A picture already filling the screen zooms in instead.
    final scale = fill / fit > 1.05 ? min(fill / fit, 6.0) : 2.0;
    _zoom.value =
        Matrix4.identity()
          ..translateByDouble(screen.width / 2 * (1 - scale), screen.height / 2 * (1 - scale), 0, 1)
          ..scaleByDouble(scale, scale, 1, 1);
  }

  void _showNotice(String text) {
    if (!mounted) return;
    ScaffoldMessenger.of(context)
      ..hideCurrentSnackBar()
      ..showSnackBar(SnackBar(content: Text(text), duration: const Duration(seconds: 5)));
  }

  bool _explained = false;
  void _toggleTouchpad() {
    if (!_view.inputAllowed) {
      showDialog<void>(
        context: context,
        builder:
            (context) => AlertDialog(
              title: Text(
                _isMobile ? 'Use this phone as a touchpad' : 'Control the PC with this mouse',
              ),
              content: Text(
                '${WindowViewState.howToAllow}\n\n'
                'It stays off until then, because it lets ${_isMobile ? 'this phone' : 'this computer'} click anything in the '
                'window you are watching.',
              ),
              actions: [
                TextButton(onPressed: () => Navigator.pop(context), child: const Text('OK')),
              ],
            ),
      );
      return;
    }
    _view.setTouchpad(!_view.touchpad);
    if (!_view.touchpad || _explained) return;
    _explained = true;
    _showNotice(
      _isMobile
          ? 'Slide to move, tap to click, tap and slide to drag. '
              'Two fingers: tap to right-click, slide to scroll, pinch to zoom.'
          : 'Over the picture, this mouse now moves, clicks and scrolls on the PC. '
              'Move it off the picture to use this app.',
    );
  }

  /// Wheel units per logical pixel: a notch is 120 units, and differs in pixels.
  static double get _wheelUnits => switch (defaultTargetPlatform) {
    TargetPlatform.linux => 120 / 53,
    TargetPlatform.macOS => 120 / 40,
    _ => 120 / 100,
  };

  /// PC pixels per logical pixel on this screen, so that the pointer keeps up with the finger.
  double get _pixelRatio {
    final size = _view.pictureSize, area = _pictureArea();
    if (size == null || area.isEmpty) return 0;
    final fit = min(area.width / size.width, area.height / size.height);
    return 1 / (fit * _zoom.value.getMaxScaleOnAxis());
  }

  void _pinch(double scale, Offset from, Offset to) {
    final area = _pictureArea();
    final old = _zoom.value.getMaxScaleOnAxis();
    final next = (old * scale).clamp(1.0, 6.0);
    final shift = _zoom.value.getTranslation();
    double place(double shift, double from, double to, double size) =>
        (to - (from - shift) / old * next).clamp(size * (1 - next), 0.0);
    _zoom.value =
        Matrix4.identity()
          ..translateByDouble(
            place(shift.x, from.dx, to.dx, area.width),
            place(shift.y, from.dy, to.dy, area.height),
            0,
            1,
          )
          ..scaleByDouble(next, next, 1, 1);
  }

  Future<void> _chooseKeep() async {
    final choice = await showDialog<int>(
      context: context,
      builder:
          (context) => SimpleDialog(
            title: const Text('Keep in view on the PC'),
            children: [
              const Padding(
                padding: EdgeInsets.fromLTRB(24, 0, 24, 12),
                child: Text(
                  'While you watch, the window stays above the others and opens again if it is '
                  'minimized. Afterwards it goes back to where it was.',
                ),
              ),
              for (final (value, label) in _view.keepChoices)
                ListTile(
                  leading: Icon(
                    value == _view.keep
                        ? Icons.radio_button_checked_rounded
                        : Icons.radio_button_off_rounded,
                  ),
                  title: Text(label),
                  selected: value == _view.keep,
                  onTap: () => Navigator.pop(context, value),
                ),
            ],
          ),
    );
    if (choice != null && mounted) _view.setKeep(choice);
  }

  Widget _audioButtons() {
    final audio = widget.audio;
    if (audio == null) return const SizedBox.shrink();
    return ValueListenableBuilder<ViewerAudio>(
      valueListenable: audio,
      builder:
          (_, state, __) => Row(
            mainAxisSize: MainAxisSize.min,
            children: [
              IconButton(
                key: const ValueKey('viewer-mute'),
                tooltip: state.muted ? 'Unmute PC audio' : 'Mute PC audio',
                icon: Icon(state.muted ? Icons.volume_off_rounded : Icons.volume_up_rounded),
                onPressed: widget.onToggleMute,
              ),
              IconButton(
                key: const ValueKey('viewer-mic'),
                tooltip: state.micOn ? 'Turn microphone off' : 'Turn microphone on',
                icon: Icon(state.micOn ? Icons.mic_rounded : Icons.mic_off_rounded),
                onPressed: state.micEnabled ? widget.onToggleMic : null,
              ),
            ],
          ),
    );
  }

  @override
  Widget build(BuildContext context) {
    final selected = _view.selected;
    // Back leaves fullscreen first, then the picture, then the viewer.
    return PopScope(
      canPop: selected == null,
      onPopInvokedWithResult: (didPop, _) {
        if (didPop) return;
        !_controls || _fullscreen ? _exitFullscreen() : _view.deselect();
      },
      child: _buildScaffold(selected),
    );
  }

  Widget _buildScaffold(PcWindow? selected) {
    return Scaffold(
      backgroundColor: Colors.black,
      appBar:
          _controls
              ? AppBar(
                title: Text(selected?.title ?? 'PC windows', overflow: TextOverflow.ellipsis),
                actions: [
                  if (selected == null)
                    IconButton(
                      tooltip: 'Refresh list',
                      icon: const Icon(Icons.refresh_rounded),
                      onPressed: _view.refresh,
                    )
                  else ...[
                    _audioButtons(),
                    IconButton(
                      key: const ValueKey('video-touchpad'),
                      tooltip: _view.touchpad ? 'Turn touchpad off' : 'Use as touchpad',
                      isSelected: _view.touchpad,
                      icon: const Icon(Icons.mouse_outlined),
                      selectedIcon: const Icon(Icons.mouse_rounded),
                      onPressed: _toggleTouchpad,
                    ),
                    IconButton(
                      key: const ValueKey('video-fullscreen'),
                      tooltip: 'Full screen',
                      icon: const Icon(Icons.fullscreen_rounded),
                      onPressed: _enterFullscreen,
                    ),
                  ],
                  PopupMenuButton<int>(
                    key: const ValueKey('video-quality'),
                    tooltip: 'Video options',
                    icon: const Icon(Icons.tune_rounded),
                    onSelected: (value) {
                      if (value == -1) {
                        _view.toggleStats();
                      } else if (value == -2) {
                        _view.raise();
                      } else if (value == -3) {
                        _chooseKeep();
                      } else if (value >= 1000) {
                        _view.setFps(value - 1000);
                      } else {
                        _view.setQuality(value);
                      }
                    },
                    itemBuilder:
                        (_) => [
                          if (_view.serverName.isNotEmpty)
                            PopupMenuItem(
                              enabled: false,
                              child: Text(
                                'Saved for ${_view.serverName}',
                                overflow: TextOverflow.ellipsis,
                              ),
                            ),
                          for (final entry in WindowViewState.qualities.entries)
                            CheckedPopupMenuItem(
                              value: entry.key,
                              checked: entry.key == _view.quality,
                              child: Text(entry.value),
                            ),
                          const PopupMenuDivider(),
                          for (final fps in _view.fpsChoices)
                            CheckedPopupMenuItem(
                              value: 1000 + fps,
                              checked: fps == _view.fps,
                              child: Text('$fps fps'),
                            ),
                          const PopupMenuDivider(),
                          CheckedPopupMenuItem(
                            value: -1,
                            checked: _view.showStats,
                            child: const Text('Show latency'),
                          ),
                          CheckedPopupMenuItem(
                            value: -3,
                            checked: _view.keep > 0,
                            child: const Text('Keep in view'),
                          ),
                          if (selected != null && !selected.isDisplay)
                            const PopupMenuItem(value: -2, child: Text('Bring to front on PC')),
                        ],
                  ),
                ],
              )
              : null,
      body: selected == null ? _buildList() : _buildPicture(),
      bottomNavigationBar: selected != null && _controls ? _buildSwitcher() : null,
    );
  }

  Widget _buildList() {
    final view = _view;
    if (view.windows.isEmpty) {
      return Center(
        child: Padding(
          padding: const EdgeInsets.all(24),
          child: Text(
            view.message.isNotEmpty
                ? view.message
                : view.listLoaded
                ? 'No windows are open on the PC.'
                : 'Loading PC windows...',
            textAlign: TextAlign.center,
          ),
        ),
      );
    }
    return ListView(
      children: [
        if (view.message.isNotEmpty)
          Padding(
            padding: const EdgeInsets.all(16),
            child: Semantics(liveRegion: true, child: Text(view.message)),
          ),
        for (final window in view.windows)
          ListTile(
            key: ValueKey('window-${window.kind}-${window.id}'),
            leading: Icon(window.isDisplay ? Icons.monitor_rounded : Icons.web_asset_rounded),
            title: Text(window.title, maxLines: 2, overflow: TextOverflow.ellipsis),
            subtitle: Text(
              [
                window.isDisplay ? 'Entire display' : window.app,
                if (window.minimized)
                  'minimized, opens on the PC'
                else if (window.width > 0)
                  '${window.width} × ${window.height}',
              ].join(' · '),
            ),
            onTap: () => view.select(window),
          ),
      ],
    );
  }

  final GlobalKey _area = GlobalKey();
  Size _pictureArea() =>
      (_area.currentContext?.findRenderObject() as RenderBox?)?.size ?? Size.zero;

  Widget _buildPicture() {
    final size = _view.pictureSize, texture = _view.textureId;
    return Semantics(
      label:
          'Live view of ${_view.selected?.title}. Tap to ${_controls ? 'hide' : 'show'} controls.',
      onTap: _toggleControls,
      child: Stack(
        key: _area,
        fit: StackFit.expand,
        children: [
          // Below the buttons: waiting for a double tap would delay them.
          GestureDetector(
            behavior: HitTestBehavior.opaque,
            excludeFromSemantics: true,
            onTap: _toggleControls,
            onDoubleTap: () => _toggleFill(_pictureArea()),
            child: ColoredBox(
              color: Colors.black,
              child:
                  (size != null && texture != null)
                      ? InteractiveViewer(
                        transformationController: _zoom,
                        maxScale: 6,
                        child: Center(
                          child: AspectRatio(
                            aspectRatio: size.width / size.height,
                            child: Texture(textureId: texture),
                          ),
                        ),
                      )
                      : _view.message.isEmpty
                      ? const Center(child: CircularProgressIndicator())
                      : const SizedBox.expand(),
            ),
          ),
          if (_view.touchpad && size != null)
            Semantics(
              label: 'Touchpad for the PC',
              child: Touchpad(
                key: const ValueKey('touchpad'),
                onMove: (delta) => _view.moveMouse(delta * _pixelRatio),
                // The page follows the fingers; a wheel notch is about 100 pixels in most programs.
                onScroll:
                    (delta) => _view.scrollMouse(Offset(-delta.dx, delta.dy) * _pixelRatio * 1.2),
                onWheel: (delta) => _view.scrollMouse(Offset(delta.dx, -delta.dy) * _wheelUnits),
                onButton: _view.pressMouse,
                onZoom: _pinch,
              ),
            ),
          // Touches go to the PC, so hidden controls need a button of their own.
          if (_view.touchpad && !_controls)
            Positioned(
              right: 8,
              top: 8,
              child: SafeArea(
                child: IconButton.filled(
                  key: const ValueKey('touchpad-controls'),
                  tooltip: 'Show controls',
                  style: IconButton.styleFrom(backgroundColor: Colors.black54),
                  color: Colors.white70,
                  icon: const Icon(Icons.expand_more_rounded),
                  onPressed: _toggleControls,
                ),
              ),
            ),
          if (_view.message.isNotEmpty)
            Center(
              child: Container(
                margin: const EdgeInsets.all(24),
                padding: const EdgeInsets.all(16),
                color: Colors.black87,
                child: Semantics(
                  liveRegion: true,
                  child: SingleChildScrollView(
                    child: Column(
                      mainAxisSize: MainAxisSize.min,
                      children: [
                        Text(
                          _view.message,
                          key: const ValueKey('video-message'),
                          textAlign: TextAlign.center,
                          style: const TextStyle(color: Colors.white),
                        ),
                        const SizedBox(height: 8),
                        if (_view.canRaise)
                          FilledButton(onPressed: _view.raise, child: const Text('Show on PC'))
                        else
                          FilledButton(
                            onPressed: () => _view.select(_view.selected!),
                            child: const Text('Try again'),
                          ),
                      ],
                    ),
                  ),
                ),
              ),
            ),
          if (_view.showStats && _view.stats != null)
            Positioned(
              left: 8,
              top: 8,
              child: SafeArea(
                child: Container(
                  padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 4),
                  color: Colors.black54,
                  child: Text(
                    _view.stats!.summary,
                    key: const ValueKey('video-stats'),
                    style: const TextStyle(color: Colors.white, fontSize: 13),
                  ),
                ),
              ),
            ),
        ],
      ),
    );
  }

  final GlobalKey _selectedChip = GlobalKey();

  Widget _buildSwitcher() {
    return Material(
      child: SafeArea(
        top: false,
        child: Row(
          children: [
            IconButton(
              tooltip: 'Previous window',
              icon: const Icon(Icons.chevron_left_rounded),
              onPressed: () => _view.step(-1),
            ),
            Expanded(
              child: SingleChildScrollView(
                scrollDirection: Axis.horizontal,
                child: Row(
                  children: [
                    for (final window in _view.windows)
                      Padding(
                        key: window.sameSource(_view.selected) ? _selectedChip : null,
                        padding: const EdgeInsets.symmetric(horizontal: 4, vertical: 8),
                        child: ChoiceChip(
                          key: ValueKey('switch-${window.kind}-${window.id}'),
                          selected: window.sameSource(_view.selected),
                          onSelected: (_) => _view.select(window),
                          label: ConstrainedBox(
                            constraints: const BoxConstraints(maxWidth: 160),
                            child: Text(window.title, overflow: TextOverflow.ellipsis),
                          ),
                        ),
                      ),
                  ],
                ),
              ),
            ),
            IconButton(
              tooltip: 'Next window',
              icon: const Icon(Icons.chevron_right_rounded),
              onPressed: () => _view.step(1),
            ),
          ],
        ),
      ),
    );
  }
}
