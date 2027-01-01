import 'dart:convert';
import 'package:audiobridge/touchpad.dart';
import 'package:audiobridge/window_view.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  const channel = MethodChannel('window-view-test');
  late WindowViewState view;
  late List<MethodCall> calls;
  late Map<String, Object> stats;
  var screenFps = 120;

  Map<String, Object> window(int id, String title, {int kind = 0}) => {
    'id': id,
    'kind': kind,
    'app': 'Discord',
    'title': title,
    'minimized': false,
  };
  void page(int list, int page, int pages, List<Object> windows) => view.receiveState(
    jsonEncode({'type': 'windows', 'list': list, 'page': page, 'pages': pages, 'windows': windows}),
  );
  Iterable<Map> requests(int op) => calls
      .where((c) => c.method == 'videoRequest')
      .map((c) => c.arguments as Map)
      .where((a) => a['op'] == op);
  void format(int stream, {int width = 1280, int height = 720}) => view.receiveFormat(
    jsonEncode({
      'stream': stream,
      'width': width,
      'height': height,
      'sourceWidth': 1600,
      'sourceHeight': 900,
    }),
  );

  setUp(() {
    calls = [];
    screenFps = 120;
    stats = {
      'rendered': 1,
      'bytes': 1,
      'recoveries': 0,
      'hostMs': 8.0,
      'decodeMs': 12.0,
      'idleMs': 5.0,
      'rttMs': 4.0,
    };
    view = WindowViewState(channel);
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger.setMockMethodCallHandler(
      channel,
      (call) async {
        calls.add(call);
        if (call.method == 'videoStats') return stats;
        if (call.method == 'videoMaxFps') return screenFps;
        if (call.method == 'videoFps') return null;
        return call.method == 'videoOpen' ? 7 : true;
      },
    );
  });
  tearDown(() => view.dispose());

  testWidgets('Lists, watches, switches and stops', (tester) async {
    await tester.pumpWidget(MaterialApp(home: WindowViewPage(view: view)));
    await tester.pump();
    expect(find.text('Loading PC windows...'), findsOneWidget);
    expect(requests(WindowViewState.opList), isNotEmpty);

    // Pages may arrive in any order; the list appears once complete.
    page(1, 1, 2, [window(3, 'Display 1', kind: 1)]);
    await tester.pump();
    expect(find.text('Loading PC windows...'), findsOneWidget);
    page(1, 0, 2, [window(1, 'Stream popout'), window(2, 'General')]);
    await tester.pump();
    expect(find.text('Entire display'), findsOneWidget);

    await tester.tap(find.text('Stream popout'));
    await tester.pump();
    var start = requests(WindowViewState.opStart).last;
    expect(start['source'], 1);
    final first = start['stream'] as int;
    format(first);
    await tester.pump();
    expect(find.byType(Texture), findsOneWidget);
    expect(calls.where((c) => c.method == 'videoSurface').single.arguments, {
      'width': 1280,
      'height': 720,
    });

    // Switching is a single request on the same connection and texture.
    await tester.tap(find.byTooltip('Next window'));
    await tester.pump();
    start = requests(WindowViewState.opStart).last;
    expect(start['source'], 2);
    expect(start['stream'], isNot(first));
    expect(find.byType(Texture), findsNothing);
    format(first); // late picture from the previous window
    await tester.pump();
    expect(find.byType(Texture), findsNothing);
    format(start['stream'] as int);
    await tester.pump();
    expect(find.byType(Texture), findsOneWidget);
    expect(calls.where((c) => c.method == 'videoSurface'), hasLength(1));

    // Tapping the picture leaves only the picture.
    await tester.tapAt(tester.getCenter(find.byType(Texture)));
    await tester.pump(const Duration(milliseconds: 400)); // not a double tap
    expect(find.byType(AppBar), findsNothing);

    // A closed window returns to the list with an explanation.
    view.receiveState(
      jsonEncode({
        'type': 'state',
        'stream': start['stream'],
        'state': 'ended',
        'message': 'That window was closed.',
      }),
    );
    await tester.pump();
    expect(find.text('That window was closed.'), findsOneWidget);
    expect(find.byType(ListTile), findsNWidgets(3));

    await tester.tap(find.text('General'));
    await tester.pump();
    await tester.pumpWidget(const SizedBox());
    expect(
      requests(WindowViewState.opStop).last['stream'],
      requests(WindowViewState.opStart).last['stream'],
    );
    expect(calls.last.method, 'videoClose');
  });

  testWidgets('Repeats an unanswered request, then reports it', (tester) async {
    await tester.pumpWidget(MaterialApp(home: WindowViewPage(view: view)));
    page(1, 0, 1, [window(1, 'Stream')]);
    await tester.pump();
    await tester.tap(find.text('Stream'));
    await tester.pump(const Duration(seconds: 2));
    expect(requests(WindowViewState.opStart), hasLength(2));
    await tester.pump(const Duration(seconds: 5));
    expect(find.textContaining('No picture arrived'), findsOneWidget);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Background stops video and foreground resumes it', (tester) async {
    await tester.pumpWidget(MaterialApp(home: WindowViewPage(view: view)));
    page(1, 0, 1, [window(1, 'Stream')]);
    await tester.pump();
    await tester.tap(find.text('Stream'));
    await tester.pump();
    view.setForeground(false);
    expect(requests(WindowViewState.opStop), hasLength(1));
    view.setForeground(true);
    expect(requests(WindowViewState.opStart), hasLength(2));
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Explains a missing Admin permission', (tester) async {
    await tester.pumpWidget(MaterialApp(home: WindowViewPage(view: view)));
    view.receiveState(
      jsonEncode({
        'type': 'state',
        'stream': 0,
        'state': 'denied',
        'message': 'Watching PC windows needs Admin.',
      }),
    );
    await tester.pump();
    expect(find.text('Watching PC windows needs Admin.'), findsOneWidget);
    await tester.pumpWidget(const SizedBox());
  });

  Future<int> watch(
    WidgetTester tester, {
    ValueNotifier<ViewerAudio>? audio,
    VoidCallback? onMute,
  }) async {
    await tester.pumpWidget(
      MaterialApp(home: WindowViewPage(view: view, audio: audio, onToggleMute: onMute)),
    );
    await tester.pump();
    page(1, 0, 1, [window(1, 'Stream')]);
    await tester.pump();
    await tester.tap(find.text('Stream'));
    final stream = requests(WindowViewState.opStart).last['stream'] as int;
    format(stream);
    await tester.pump();
    return stream;
  }

  testWidgets('Reopening attaches the new texture at an unchanged size', (tester) async {
    await watch(tester);
    await tester.pumpWidget(const SizedBox());
    calls.clear();
    await watch(tester);
    expect(calls.where((c) => c.method == 'videoSurface'), hasLength(1));
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Offers to show a covered window on the PC', (tester) async {
    final stream = await watch(tester);
    view.receiveState(
      jsonEncode({'type': 'state', 'stream': stream, 'state': 'covered', 'message': 'Covered.'}),
    );
    await tester.pump();
    await tester.tap(find.text('Show on PC'));
    expect(requests(WindowViewState.opRaise).single['stream'], stream);
    // A covered window is quiet for a good reason and is not restarted.
    for (var i = 0; i < 8; ++i) {
      await tester.pump(const Duration(seconds: 1));
    }
    expect(requests(WindowViewState.opStart), hasLength(1));
    view.receiveState(
      jsonEncode({'type': 'state', 'stream': stream, 'state': 'streaming', 'message': ''}),
    );
    await tester.pump();
    expect(find.text('Show on PC'), findsNothing);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Restarts a stream that went silent', (tester) async {
    await watch(tester);
    for (var i = 0; i < 6; ++i) {
      await tester.pump(const Duration(seconds: 1));
    }
    expect(requests(WindowViewState.opStart), hasLength(2));
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Shows latency, mutes in place and steps back out', (tester) async {
    var mutes = 0;
    final audio = ValueNotifier(const ViewerAudio());
    await watch(tester, audio: audio, onMute: () => ++mutes);
    await tester.tap(find.byKey(const ValueKey('viewer-mute')));
    expect(mutes, 1);
    audio.value = const ViewerAudio(muted: true);
    await tester.pump();
    expect(find.byTooltip('Unmute PC audio'), findsOneWidget);

    await tester.tap(find.byKey(const ValueKey('video-quality')));
    await tester.pumpAndSettle();
    await tester.tap(find.text('Show latency'));
    await tester.pumpAndSettle();
    for (var i = 0; i < 3; ++i) {
      stats = {...stats, 'rendered': 60 * (i + 1), 'bytes': 1000000 * (i + 1)};
      await tester.pump(const Duration(seconds: 1));
      await tester.pump();
    }
    expect(find.textContaining('22 ms'), findsOneWidget);

    // Back: full screen, then the picture, then the viewer.
    await tester.tap(find.byKey(const ValueKey('video-fullscreen')));
    await tester.pump();
    expect(find.byType(AppBar), findsNothing);
    await tester.binding.handlePopRoute();
    await tester.pump();
    expect(find.byType(AppBar), findsOneWidget);
    expect(find.byType(Texture), findsOneWidget);
    await tester.binding.handlePopRoute();
    await tester.pump();
    expect(find.byType(ListTile), findsOneWidget);
    await tester.pumpWidget(const SizedBox());
    audio.dispose();
  });

  testWidgets('Windows keep their place and stepping leaves minimized ones alone', (tester) async {
    await watch(tester);
    List<int> ids() => [for (final w in view.windows) w.id];
    page(2, 0, 1, [
      {...window(9, 'Hidden'), 'minimized': true},
      window(2, 'Second'),
      window(1, 'Stream'),
    ]);
    expect(ids(), [1, 2, 9]);
    page(3, 0, 1, [
      window(2, 'Second'),
      window(1, 'Stream'),
      {...window(9, 'Hidden'), 'minimized': true},
    ]);
    expect(ids(), [1, 2, 9]);
    view.step(1);
    expect(view.selected!.id, 2);
    view.step(1);
    expect(view.selected!.id, 1);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Double tap fills the screen, then fits again', (tester) async {
    await watch(tester);
    double scale() =>
        tester
            .widget<InteractiveViewer>(find.byType(InteractiveViewer))
            .transformationController!
            .value
            .getMaxScaleOnAxis();
    Future<void> doubleTap() async {
      final center = tester.getCenter(find.byType(InteractiveViewer));
      await tester.tapAt(center);
      await tester.pump(const Duration(milliseconds: 80));
      await tester.tapAt(center);
      await tester.pump(const Duration(milliseconds: 400));
    }

    await doubleTap();
    expect(scale(), greaterThan(1.05));
    expect(find.byType(AppBar), findsOneWidget); // not mistaken for two single taps
    await doubleTap();
    expect(scale(), closeTo(1, 0.001));
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Rotating the phone fits the picture again', (tester) async {
    tester.view.devicePixelRatio = 1;
    tester.view.physicalSize = const Size(400, 800);
    addTearDown(tester.view.reset);
    await watch(tester);
    final zoom =
        tester.widget<InteractiveViewer>(find.byType(InteractiveViewer)).transformationController!;
    zoom.value = Matrix4.diagonal3Values(3, 3, 1);
    tester.view.physicalSize = const Size(400, 700); // still portrait, e.g. a system bar
    await tester.pump();
    expect(zoom.value.getMaxScaleOnAxis(), 3);
    tester.view.physicalSize = const Size(800, 400);
    await tester.pump();
    expect(zoom.value.getMaxScaleOnAxis(), 1);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('The window bar keeps the current window in sight', (tester) async {
    tester.view.devicePixelRatio = 1;
    tester.view.physicalSize = const Size(400, 800);
    addTearDown(tester.view.reset);
    await watch(tester);
    void expectInSight() {
      final chip = tester.getRect(find.byKey(const ValueKey('switch-0-1')));
      expect(chip.left, greaterThanOrEqualTo(0));
      expect(chip.right, lessThanOrEqualTo(400));
    }

    // Other windows opening earlier in the list push it along.
    view.windows = [];
    page(2, 0, 1, [
      for (var i = 10; i < 20; ++i) window(i, 'Another window $i'),
      window(1, 'Stream'),
    ]);
    await tester.pumpAndSettle();
    expectInSight();
    for (var i = 0; i < 2; ++i) {
      await tester.tapAt(tester.getCenter(find.byType(InteractiveViewer)));
      await tester.pumpAndSettle(const Duration(milliseconds: 400));
    }
    expectInSight();
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Frame rate is chosen per quality and remembered per PC', (tester) async {
    String? saved;
    view.onOptionsChanged = (json) => saved = json;
    view.useServer('AA', 'Desk PC');
    await watch(tester);
    expect(requests(1).last['fps'], 60);
    await tester.tap(find.byKey(const ValueKey('video-quality')));
    await tester.pumpAndSettle();
    expect(find.text('Saved for Desk PC'), findsOneWidget);
    await tester.tap(find.text('120 fps'));
    await tester.pumpAndSettle();
    expect(requests(1).last['fps'], 120);
    expect(calls.lastWhere((c) => c.method == 'videoFps').arguments, {'fps': 120});
    view.setQuality(0);
    expect(requests(1).last['fps'], 30);
    view.setQuality(1);
    expect(requests(1).last['fps'], 120);
    view.deselect();
    expect(calls.lastWhere((c) => c.method == 'videoFps').arguments, {'fps': 0});

    // Another PC has its own options, and neither disturbs the other.
    final next = WindowViewState(channel)..restoreOptions(saved!);
    next.onOptionsChanged = (json) => saved = json;
    next.useServer('BB', 'Laptop');
    expect((next.quality, next.fps, next.showStats), (1, 60, false));
    next.setQuality(2);
    next.toggleStats();
    next.useServer('AA', 'Desk PC');
    expect((next.quality, next.fps, next.showStats), (1, 120, false));
    next.restoreOptions(saved!);
    next.useServer('BB', 'Laptop');
    expect((next.quality, next.fps, next.showStats), (2, 60, true));

    next.restoreOptions('{"servers":{"CC":{"quality":7,"fps":{"1":9000}},"DD":5}}');
    for (final id in ['CC', 'DD']) {
      next.useServer(id, 'Damaged');
      expect((next.quality, next.fps), (1, 60));
    }
    next.dispose();
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Offers only rates the screen can show', (tester) async {
    screenFps = 60;
    await watch(tester);
    expect(view.fpsChoices, [30, 60]);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Keeps the window in view on a chosen display', (tester) async {
    view.useServer('AA', 'Desk PC');
    await watch(tester);
    expect(requests(1).last['keep'], 0);
    page(2, 0, 1, [
      window(1, 'Stream'),
      window(0, 'Display 1', kind: 1),
      window(2, 'Display 3', kind: 1),
    ]);
    await tester.tap(find.byKey(const ValueKey('video-quality')));
    await tester.pumpAndSettle();
    await tester.tap(find.text('Keep in view'));
    await tester.pumpAndSettle();
    await tester.tap(find.text('On top, on Display 3'));
    await tester.pumpAndSettle();
    expect(requests(1).last['keep'], 4);
    view.useServer('BB', 'Laptop');
    expect(view.keep, 0);
    view.useServer('AA', 'Desk PC');
    expect(view.keep, 4);
    await tester.pumpWidget(const SizedBox());
  });

  group('Remote control', () {
    List<List<Object?>> mouse() => [
      for (final call in calls)
        if (call.method == 'videoMouse')
          [call.arguments['kind'], call.arguments['a'], call.arguments['b']],
    ];
    List<Object?> inputStates() => [
      for (final call in calls)
        if (call.method == 'videoInput') call.arguments['on'],
    ];
    Future<void> watch(WidgetTester tester) async {
      await tester.pumpWidget(MaterialApp(home: WindowViewPage(view: view)));
      await tester.pump();
      page(1, 0, 1, [window(1, 'Game'), window(2, 'Chat')]);
      await tester.pump();
      await tester.tap(find.text('Game'));
      await tester.pump();
      format(requests(WindowViewState.opStart).last['stream'] as int);
      await tester.pump();
    }

    testWidgets('The touchpad needs permission from the PC and ends with it', (tester) async {
      await watch(tester);
      await tester.tap(find.byKey(const ValueKey('video-touchpad')));
      await tester.pumpAndSettle();
      expect(find.textContaining('Allow remote control'), findsOneWidget);
      await tester.tap(find.text('OK'));
      await tester.pumpAndSettle();
      expect(find.byKey(const ValueKey('touchpad')), findsNothing);
      expect(inputStates(), isEmpty);

      view.setInputAllowed(true);
      await tester.pump();
      await tester.tap(find.byKey(const ValueKey('video-touchpad')));
      await tester.pump();
      expect(find.byKey(const ValueKey('touchpad')), findsOneWidget);
      expect(inputStates(), [true]);
      view.setInputAllowed(false);
      await tester.pump();
      expect(find.byKey(const ValueKey('touchpad')), findsNothing);
      expect(inputStates(), [true, false]);
      expect(mouse(), isEmpty);
      await tester.pumpWidget(const SizedBox());
    });

    testWidgets('Touches become movement, clicks, drags, scrolling and zoom', (tester) async {
      view.setInputAllowed(true);
      await watch(tester);
      await tester.tap(find.byKey(const ValueKey('video-touchpad')));
      await tester.pump();
      final pad = tester.getCenter(find.byKey(const ValueKey('touchpad')));
      // The 1600 pixel wide window fills the 800 pixel wide screen: 2 PC pixels per pixel.
      var finger = await tester.startGesture(pad);
      await finger.moveBy(const Offset(4, 0));
      expect(mouse(), isEmpty); // could still be a tap
      await finger.moveBy(const Offset(10, 0));
      await finger.moveBy(const Offset(0, -10));
      await finger.up();
      await tester.pump(const Duration(seconds: 1));
      expect(mouse(), [
        [0, 20, 0],
        [0, 0, -20],
      ]);

      // A tap presses at once and lets go shortly after.
      calls.clear();
      await tester.tapAt(pad);
      expect(mouse(), [
        [2, 0, 1],
      ]);
      await tester.pump(const Duration(milliseconds: 200));
      expect(mouse().last, [2, 0, 0]);
      expect(find.byType(AppBar), findsOneWidget); // and does not hide the controls

      // Two taps are two clicks.
      calls.clear();
      await tester.tapAt(pad);
      await tester.pump(const Duration(milliseconds: 80));
      await tester.tapAt(pad);
      await tester.pump(const Duration(milliseconds: 200));
      expect(mouse(), [
        [2, 0, 1],
        [2, 0, 0],
        [2, 0, 1],
        [2, 0, 0],
      ]);

      // Tap, then hold and move: a drag, released with the finger.
      calls.clear();
      await tester.tapAt(pad);
      await tester.pump(const Duration(milliseconds: 80));
      finger = await tester.startGesture(pad);
      await finger.moveBy(const Offset(20, 0));
      await tester.pump(const Duration(seconds: 1));
      expect(mouse(), [
        [2, 0, 1],
        [0, 40, 0],
      ]);
      await finger.up();
      expect(mouse().last, [2, 0, 0]);

      // Two fingers: tap, scroll, pinch.
      calls.clear();
      finger = await tester.startGesture(pad, pointer: 21);
      var second = await tester.startGesture(pad + const Offset(60, 0), pointer: 22);
      await finger.up();
      await second.up();
      expect(mouse(), [
        [2, 1, 1],
        [2, 1, 0],
      ]);
      calls.clear();
      finger = await tester.startGesture(pad, pointer: 23);
      second = await tester.startGesture(pad + const Offset(60, 0), pointer: 24);
      for (var i = 0; i < 10; ++i) {
        await finger.moveBy(const Offset(0, 5));
        await second.moveBy(const Offset(0, 5));
      }
      await finger.up();
      await second.moveBy(const Offset(0, 50)); // one finger left over does nothing
      await second.up();
      expect(mouse().every((m) => m[0] == 1 && m[1] == 0 && (m[2] as int) > 0), isTrue);
      final scrolled = mouse().fold<int>(0, (sum, m) => sum + (m[2] as int));
      expect(scrolled, inInclusiveRange(90, 120)); // 50 px minus the slop, x 2 x 1.2
      calls.clear();
      finger = await tester.startGesture(pad, pointer: 25);
      second = await tester.startGesture(pad + const Offset(60, 0), pointer: 26);
      await second.moveBy(const Offset(30, 0));
      await second.moveBy(const Offset(90, 0));
      await finger.up();
      await second.up();
      expect(mouse(), isEmpty);
      final zoom =
          tester
              .widget<InteractiveViewer>(find.byType(InteractiveViewer))
              .transformationController!;
      expect(zoom.value.getMaxScaleOnAxis(), closeTo(2, 0.01));

      // Leaving releases a held button.
      await tester.pump(const Duration(seconds: 1));
      calls.clear();
      await tester.tapAt(pad);
      await tester.pumpWidget(const SizedBox());
      expect(mouse(), [
        [2, 0, 1],
        [2, 0, 0],
      ]);
    });

    testWidgets('With hidden controls a button brings them back', (tester) async {
      view.setInputAllowed(true);
      await watch(tester);
      await tester.tap(find.byKey(const ValueKey('video-touchpad')));
      await tester.pump();
      await tester.tap(find.byKey(const ValueKey('video-fullscreen')));
      await tester.pump();
      expect(find.byType(AppBar), findsNothing);
      await tester.tap(find.byKey(const ValueKey('touchpad-controls')));
      await tester.pump();
      expect(find.byType(AppBar), findsOneWidget);
      expect(mouse(), isEmpty);
      await tester.pumpWidget(const SizedBox());
    });

    testWidgets('A controller works without the touchpad, once the PC allows it', (tester) async {
      await watch(tester);
      view.receiveGamepad('Xbox Controller');
      await tester.pump();
      expect(find.textContaining('To use Xbox Controller'), findsOneWidget);
      expect(inputStates(), isEmpty);
      view.setInputAllowed(true);
      await tester.pumpAndSettle();
      expect(find.text('Xbox Controller is connected to the PC.'), findsOneWidget);
      expect(inputStates(), [true]);

      // Switching windows keeps it; the list and the background do not.
      await tester.tap(find.byTooltip('Next window'));
      await tester.pump();
      expect(inputStates(), [true]);
      view.setForeground(false);
      expect(inputStates(), [true, false]);
      view.setForeground(true);
      expect(inputStates(), [true, false, true]);
      view.receiveGamepad(null);
      expect(inputStates(), [true, false, true, false]);

      final stream = requests(WindowViewState.opStart).last['stream'];
      view.receiveState(
        jsonEncode({'type': 'input', 'stream': stream, 'message': 'Needs a driver.'}),
      );
      await tester.pump(const Duration(milliseconds: 400)); // the last message leaves
      await tester.pump(const Duration(milliseconds: 400));
      expect(find.text('Needs a driver.'), findsOneWidget);
      await tester.pumpWidget(const SizedBox());
    });

    testWidgets('Physical mouse wheel scroll and secondary/middle clicks forward cleanly', (
      tester,
    ) async {
      view.setInputAllowed(true);
      await watch(tester);
      await tester.tap(find.byKey(const ValueKey('video-touchpad')));
      await tester.pump();
      final pad = tester.getCenter(find.byKey(const ValueKey('touchpad')));

      // Wheel down -> negative Y wheel delta; wheel up -> positive Y; wheel right -> positive X.
      calls.clear();
      tester.binding.handlePointerEvent(
        PointerScrollEvent(position: pad, scrollDelta: const Offset(0, 50)),
      );
      await tester.pump();
      expect(mouse(), [
        [1, 0, -60],
      ]);

      calls.clear();
      tester.binding.handlePointerEvent(
        PointerScrollEvent(position: pad, scrollDelta: const Offset(0, -50)),
      );
      await tester.pump();
      expect(mouse(), [
        [1, 0, 60],
      ]);

      calls.clear();
      tester.binding.handlePointerEvent(
        PointerScrollEvent(position: pad, scrollDelta: const Offset(25, 0)),
      );
      await tester.pump();
      expect(mouse(), [
        [1, 30, 0],
      ]);

      // Secondary (right) mouse click & drag without stray left click.
      calls.clear();
      var rightClick = await tester.startGesture(
        pad,
        kind: PointerDeviceKind.mouse,
        buttons: kSecondaryMouseButton,
      );
      await rightClick.moveBy(const Offset(10, -5));
      await rightClick.up();
      await tester.pump(const Duration(milliseconds: 200));
      expect(mouse(), [
        [2, 1, 1],
        [0, 20, -10],
        [2, 1, 0],
      ]);

      // Middle mouse click press & release.
      calls.clear();
      var middleClick = await tester.startGesture(
        pad,
        kind: PointerDeviceKind.mouse,
        buttons: kMiddleMouseButton,
      );
      await middleClick.up();
      await tester.pump(const Duration(milliseconds: 200));
      expect(mouse(), [
        [2, 2, 1],
        [2, 2, 0],
      ]);

      // Leaving while a secondary mouse button is held releases it.
      calls.clear();
      await tester.startGesture(pad, kind: PointerDeviceKind.mouse, buttons: kSecondaryMouseButton);
      await tester.pumpWidget(const SizedBox());
      expect(mouse(), [
        [2, 1, 1],
        [2, 1, 0],
      ]);
    });

    testWidgets('A real mouse moves and clicks as it does here', (tester) async {
      view.setInputAllowed(true);
      await watch(tester);
      await tester.tap(find.byKey(const ValueKey('video-touchpad')));
      await tester.pump();
      final pad = tester.getCenter(find.byKey(const ValueKey('touchpad')));
      final hand = await tester.createGesture(kind: PointerDeviceKind.mouse);
      await hand.addPointer(location: pad);
      await tester.pump();
      calls.clear();
      await hand.moveTo(pad + const Offset(3, 4)); // no slop, no acceleration
      await tester.pump();
      expect(mouse(), [
        [0, 6, 8],
      ]);
      calls.clear();
      await hand.down(pad + const Offset(3, 4));
      expect(mouse(), [
        [2, 0, 1],
      ]);
      await hand.moveBy(const Offset(1, 0));
      await hand.up();
      expect(mouse().sublist(1), [
        [0, 2, 0],
        [2, 0, 0],
      ]);
      await tester.pumpWidget(const SizedBox());
    });

    testWidgets("A computer's touchpad scrolls and zooms", (tester) async {
      view.setInputAllowed(true);
      await watch(tester);
      await tester.tap(find.byKey(const ValueKey('video-touchpad')));
      await tester.pump();
      final pad = tester.getCenter(find.byKey(const ValueKey('touchpad')));
      calls.clear();
      var fingers = await tester.createGesture(kind: PointerDeviceKind.trackpad);
      await fingers.panZoomStart(pad);
      await fingers.panZoomUpdate(pad, pan: const Offset(0, 20));
      await fingers.panZoomUpdate(pad, pan: const Offset(0, 50));
      await fingers.panZoomEnd();
      await tester.pump();
      expect(mouse().fold<int>(0, (sum, m) => sum + (m[2] as int)), 120);
      calls.clear();
      fingers = await tester.createGesture(kind: PointerDeviceKind.trackpad);
      await fingers.panZoomStart(pad);
      await fingers.panZoomUpdate(pad, scale: 1.2);
      await fingers.panZoomUpdate(pad, scale: 2);
      await fingers.panZoomEnd();
      await tester.pump();
      expect(mouse(), isEmpty);
      final viewer = tester.widget<InteractiveViewer>(find.byType(InteractiveViewer));
      expect(viewer.transformationController!.value.getMaxScaleOnAxis(), closeTo(2, 0.01));
      await tester.pumpWidget(const SizedBox());
    });

    testWidgets('Held buttons are let go before input is switched off', (tester) async {
      view.setInputAllowed(true);
      await watch(tester);
      await tester.tap(find.byKey(const ValueKey('video-touchpad')));
      await tester.pump();
      calls.clear();
      view.pressMouse(MouseButton.left, true);
      view.setForeground(false);
      final order = [
        for (final call in calls)
          if (call.method == 'videoMouse' || call.method == 'videoInput') call.method,
      ];
      expect(order, ['videoMouse', 'videoMouse', 'videoInput']);
      expect(mouse().last, [2, 0, 0]);
      await tester.pumpWidget(const SizedBox());
    });

    testWidgets(
      'On a computer, another program in front stops input but not the picture',
      (tester) async {
        addTearDown(() => tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed));
        view.setInputAllowed(true);
        await watch(tester);
        await tester.tap(find.byKey(const ValueKey('video-touchpad')));
        await tester.pump();
        calls.clear();
        tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
        expect(inputStates(), [false]);
        expect(requests(WindowViewState.opStop), isEmpty);
        tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.hidden);
        expect(requests(WindowViewState.opStop), hasLength(1));
        tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
        expect(requests(WindowViewState.opStart), hasLength(1));
        tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
        expect(inputStates(), [false, true]);
        await tester.pumpWidget(const SizedBox());
      },
      variant: TargetPlatformVariant.desktop(),
    );
  });

  void state(int stream, String state, String message) => view.receiveState(
    jsonEncode({'type': 'state', 'stream': stream, 'state': state, 'message': message}),
  );

  testWidgets("The PC's reason for no picture stays, and ends the requests", (tester) async {
    await watch(tester);
    view.select(view.windows.first);
    final stream = requests(WindowViewState.opStart).last['stream'] as int;
    state(stream, 'error', 'No encoder.');
    final sent = requests(WindowViewState.opStart).length;
    await tester.pump(const Duration(seconds: 8));
    expect(requests(WindowViewState.opStart), hasLength(sent));
    expect(find.text('No encoder.'), findsOneWidget);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('A denial disappears once the PC lists its windows', (tester) async {
    await tester.pumpWidget(MaterialApp(home: WindowViewPage(view: view)));
    state(0, 'denied', 'Needs Admin.');
    page(1, 0, 1, [window(1, 'Stream')]);
    await tester.pump();
    expect(find.text('Needs Admin.'), findsNothing);
    expect(find.text('Stream'), findsOneWidget);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Without video support, windows cannot be picked', (tester) async {
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger.setMockMethodCallHandler(
      channel,
      (call) async {
        calls.add(call);
        if (call.method == 'videoOpen') throw PlatformException(code: 'none');
        return call.method == 'videoMaxFps' ? 60 : null;
      },
    );
    await tester.pumpWidget(MaterialApp(home: WindowViewPage(view: view)));
    await tester.pump();
    page(1, 0, 1, [window(1, 'Stream')]);
    await tester.pump();
    await tester.tap(find.text('Stream'));
    await tester.pump();
    expect(find.text('This device cannot show video.'), findsOneWidget);
    expect(requests(WindowViewState.opStart), isEmpty);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Escape leaves the full screen', (tester) async {
    await watch(tester);
    await tester.tap(find.byKey(const ValueKey('video-fullscreen')));
    await tester.pump();
    expect(find.byType(AppBar), findsNothing);
    await tester.sendKeyEvent(LogicalKeyboardKey.escape);
    await tester.pump();
    expect(find.byType(AppBar), findsOneWidget);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Large text on a small screen fits', (tester) async {
    tester.view.physicalSize = const Size(568, 320);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    tester.platformDispatcher.textScaleFactorTestValue = 2;
    addTearDown(tester.platformDispatcher.clearTextScaleFactorTestValue);
    await tester.pumpWidget(MaterialApp(home: WindowViewPage(view: view)));
    await tester.pump();
    page(1, 0, 1, [window(1, 'Stream')]);
    await tester.pump();
    view.select(view.windows.first);
    state(
      requests(WindowViewState.opStart).last['stream'] as int,
      'covered',
      'Another program fills the screen on the PC, so the window cannot be seen at the moment. '
          'Show it to go on watching.',
    );
    await tester.pump();
    expect(tester.takeException(), isNull);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets(
    'WindowViewPage works cleanly on macOS, Linux and iOS',
    (tester) async {
      final platformCalls = <MethodCall>[];
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger.setMockMethodCallHandler(
        SystemChannels.platform,
        (call) async {
          platformCalls.add(call);
          return null;
        },
      );
      addTearDown(
        () => TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
            .setMockMethodCallHandler(SystemChannels.platform, null),
      );

      view.setInputAllowed(true);
      await watch(tester);
      expect(find.byType(Texture), findsOneWidget);

      await tester.tap(find.byKey(const ValueKey('video-fullscreen')));
      await tester.pump();
      expect(find.byType(AppBar), findsNothing);

      await tester.binding.handlePopRoute();
      await tester.pump();
      expect(find.byType(AppBar), findsOneWidget);

      await tester.tap(find.byKey(const ValueKey('video-touchpad')));
      await tester.pump();
      expect(find.byKey(const ValueKey('touchpad')), findsOneWidget);

      await tester.pumpWidget(const SizedBox());

      final orientationCalls =
          platformCalls.where((c) => c.method == 'SystemChrome.setPreferredOrientations').toList();
      final uiModeCalls =
          platformCalls.where((c) => c.method == 'SystemChrome.setEnabledSystemUIMode').toList();

      // Desktop platforms must not call mobile orientation/system-UI methods; iOS should.
      final isMobile =
          defaultTargetPlatform == TargetPlatform.iOS ||
          defaultTargetPlatform == TargetPlatform.android;
      if (isMobile) {
        expect(orientationCalls, isNotEmpty);
        expect(uiModeCalls, isNotEmpty);
      } else {
        expect(orientationCalls, isEmpty);
        expect(uiModeCalls, isEmpty);
      }
    },
    variant: TargetPlatformVariant({
      TargetPlatform.macOS,
      TargetPlatform.linux,
      TargetPlatform.iOS,
    }),
  );
}
