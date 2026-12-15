#pragma once

namespace fastchess::gui {

// Long-lived NDJSON command server for GUI clients (fastchess --gui).
// Reads one JSON object per line on stdin, writes one JSON object per line
// on stdout. All human-readable fastchess logging goes to stderr.
int runGuiServer();

}  // namespace fastchess::gui
