import 'dart:io';
import 'package:audiobridge/main.dart' as app;
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:integration_test/integration_test.dart';

// Run through linux/native/tests/run_virtual_audio_test.sh -- <flutter test command>
// so the method channel targets a synthetic, isolated audio server.
void main() {
  IntegrationTestWidgetsFlutterBinding.ensureInitialized();
  const channel = MethodChannel('com.audiobridge/audio');

  testWidgets('Linux GTK runner registers real audio and storage channels', (
    tester,
  ) async {
    expect(Platform.isLinux, isTrue);
    expect(
      Platform.environment['PULSE_SERVER'],
      startsWith('unix:/tmp/'),
      reason: 'Use the isolated virtual audio test wrapper',
    );
    app.main();
    await tester.pumpAndSettle();
    expect(find.text('Scan for Servers'), findsOneWidget);
    expect(find.text('Find server by IP address'), findsOneWidget);
    expect(find.byTooltip('App updates'), findsNothing);

    // Real UDP discovery, confined to a loopback fixture. Without this
    // response the app must not invent or blindly connect to a PC.
    final discovery = await tester.runAsync(() async {
      final socket = await RawDatagramSocket.bind(
        InternetAddress.loopbackIPv4,
        4011,
      );
      socket.listen((event) {
        if (event != RawSocketEvent.read) return;
        final datagram = socket.receive();
        if (datagram != null &&
            String.fromCharCodes(datagram.data) == 'AB_DISCOVER') {
          socket.send(
            'AB_OFFER|Linux Test PC|4012|test-discovery'.codeUnits,
            datagram.address,
            datagram.port,
          );
        }
      });
      return socket;
    });
    try {
      await tester.tap(find.text('Find server by IP address'));
      await tester.pumpAndSettle();
      await tester.enterText(find.byType(TextField), '127.0.0.1');
      await tester.tap(find.text('Find'));
      await tester.pump();
      final discoveryDeadline = DateTime.now().add(const Duration(seconds: 5));
      while (find.text('Linux Test PC').evaluate().isEmpty &&
          DateTime.now().isBefore(discoveryDeadline)) {
        await tester.pump(const Duration(milliseconds: 100));
      }
      expect(find.text('Linux Test PC'), findsOneWidget);
      await tester.tap(find.text('Stop Scanning'));
      await tester.pumpAndSettle();
    } finally {
      discovery!.close();
    }

    await tester.runAsync(() async {
      final dir = await channel.invokeMethod<String>('getAppDirectory');
      expect(dir, isNotNull);
      expect(dir, startsWith(Platform.environment['XDG_DATA_HOME']!));
      final storage = Directory(dir!);
      expect((await storage.stat()).mode & 0x1ff, 0x1c0); // 0700
      final identity = File('$dir/device_id.txt');
      final deadline = DateTime.now().add(const Duration(seconds: 2));
      while (!await identity.exists() && DateTime.now().isBefore(deadline)) {
        await Future<void>.delayed(const Duration(milliseconds: 25));
      }
      expect(await identity.exists(), isTrue);
      expect((await identity.readAsString()).trim(), isNotEmpty);
      expect((await identity.stat()).mode & 0x1ff, 0x180); // 0600

      // A real native blocking connect must be interruptible through the
      // method channel; a loopback socket holding the port never answers.
      final endpoint = await RawDatagramSocket.bind(
        InternetAddress.loopbackIPv4,
        0,
      );
      try {
        final attempt = channel.invokeMethod<String>('connect', {
          'ip': '127.0.0.1',
          'port': endpoint.port,
          'deviceName': 'GTK smoke test',
          'deviceId': 'gtk-smoke-test',
          'pskHex': '',
        });
        await Future<void>.delayed(const Duration(milliseconds: 100));
        await channel
            .invokeMethod<void>('disconnect')
            .timeout(const Duration(seconds: 2));
        expect(await attempt, 'error|cancelled');
      } finally {
        endpoint.close();
      }
      expect(await channel.invokeMethod<bool>('isConnected'), isFalse);
      expect(await channel.invokeMethod<bool>('isDtlsActive'), isFalse);

      // Playback opens a synthetic sink only; never open a physical mic.
      expect(await channel.invokeMethod<bool>('startAudio'), isTrue);
      await channel.invokeMethod<void>('setVolume', 0.4);
      await channel.invokeMethod<void>('setMuted', true);
      var state = (await channel.invokeMethod<Map>('getAudioState'))!;
      expect(state['playing'], isTrue);
      expect(state['recording'], isFalse);
      expect(state['volume'], closeTo(0.4, 0.001));
      expect(state['muted'], isTrue);
      await channel.invokeMethod<void>('stopAudio');
      state = (await channel.invokeMethod<Map>('getAudioState'))!;
      expect(state['playing'], isFalse);
      expect(state['recording'], isFalse);
    });
    await tester.pumpWidget(const SizedBox.shrink());
    await tester.pumpAndSettle();
    expect(tester.takeException(), isNull);
  });
}
