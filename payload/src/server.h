#pragma once
// Serves the stream, the phone remote and its API on 0.0.0.0:port. Doesn't return unless it can't listen.
int server_run(int port);
