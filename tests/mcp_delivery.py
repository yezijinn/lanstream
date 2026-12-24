"""Self-hosted MCP fault test. Only accepts clients on the same local interface."""
import http.server,json,ipaddress,subprocess,sys,threading
host=str(ipaddress.IPv4Address(sys.argv[2]))
events=[]
class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version='HTTP/1.1'
    def handle(self):
        try:super().handle()
        except ConnectionResetError:pass
    def log_message(self,*args):pass
    def do_POST(self):
        if self.client_address[0]!=host or self.headers.get('Authorization')!='Bearer local-test':
            self.close_connection=True
            return
        req=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        op=req.get('params',{}).get('name',req['method'])
        events.append((op,self.client_address[1],self.headers.get('Mcp-Session-Id')))
        fault=sum(r[0]=='mouse_raw_move' for r in events) if op=='mouse_raw_move' else 0
        if fault==1:
            self.close_connection=True
            return
        reply=json.dumps(dict(jsonrpc='2.0',id=req.get('id',0)+(fault==2),result={'ok':True})).encode()
        if 'id' not in req:reply=b''
        if fault==3:reply=b'{'
        self.send_response(202 if not reply else (403 if fault==5 else 200))
        if op=='initialize':self.send_header('mCp-SeSSion-Id','test-151')
        self.send_header('Connection','keep-alive')
        self.send_header('Content-Length',str(len(reply)+int(fault==4)))
        self.end_headers()
        self.wfile.write(reply)
        if fault==4:self.close_connection=True

with http.server.ThreadingHTTPServer((host,0),Handler) as srv:
    threading.Thread(target=srv.serve_forever,daemon=True).start()
    try:subprocess.run([sys.argv[1],host,str(srv.server_port)],check=True,timeout=18)
    finally:srv.shutdown()
assert [r[0] for r in events]==['initialize','notifications/initialized']+['mouse_status']*3+['mouse_raw_move','mouse_status']*5,events
assert all(r[2]=='test-151' for r in events[1:])
assert events[2][1]==events[3][1]!=events[4][1] and events[0][1]!=events[2][1]
print('PASS session, auth, reuse, idle replacement, disconnect, id, JSON, truncation, rejection, no replay')
