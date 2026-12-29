"""A web server that looks the folder up on every request, so it can be swapped for a new one."""
import functools, http.server, sys

http.server.ThreadingHTTPServer(("127.0.0.1", int(sys.argv[1])),
    functools.partial(http.server.SimpleHTTPRequestHandler, directory=sys.argv[2])).serve_forever()
