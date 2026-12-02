#pragma once
#include <flutter_linux/flutter_linux.h>

// Both entry points run on the GTK main thread.
void audiobridge_register(FlBinaryMessenger* messenger);
void audiobridge_shutdown();
