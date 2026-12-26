// esp_websocket_client follows an HTTP redirect by itself: it sends the same upgrade request,
// headers included, to whatever address the server names, and it leaves the first connection
// open. It has no option against that. The linker sends its connect calls here (--wrap in
// CMakeLists.txt), and a redirect becomes a refused connect: the client then closes the
// connection and reports the HTTP status, as it does for a 403.
#include "esp_transport.h"

int __real_esp_transport_connect(esp_transport_handle_t t, const char* host, int port, int timeout_ms);

int __wrap_esp_transport_connect(esp_transport_handle_t t, const char* host, int port, int timeout_ms) {
  const int result = __real_esp_transport_connect(t, host, port, timeout_ms);
  return result >= 300 && result < 400 ? -1 : result;  // the WebSocket transport returns a redirect's status
}
