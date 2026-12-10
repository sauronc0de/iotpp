#!/usr/bin/env python3
"""Static HTTPS server for OTA manifests and firmware images.

Serves files only: no directory listings, no uploads. The firmware refuses
redirects, so manifest URLs must name files directly.
"""
import argparse
import functools
import http.server
import ssl


class Handler(http.server.SimpleHTTPRequestHandler):
    def list_directory(self, path):
        self.send_error(404)
        return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", required=True, help="directory served at /")
    parser.add_argument("--cert", required=True)
    parser.add_argument("--key", required=True)
    parser.add_argument("--bind", default="0.0.0.0")
    parser.add_argument("--port", type=int, default=8450)
    args = parser.parse_args()

    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(args.cert, args.key)

    server = http.server.ThreadingHTTPServer((args.bind, args.port), functools.partial(Handler, directory=args.root))
    server.socket = context.wrap_socket(server.socket, server_side=True)
    print(f"OTA server on https://{args.bind}:{args.port}/ serving {args.root}", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
