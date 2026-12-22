"""Run with <path to mcp_roundtrip.exe> <phone IPv4>. Only status calls, no output."""
import json,os,subprocess,sys,urllib.request,socket,time
port=18791
def rpc(method,params=None):
    req=urllib.request.Request(f'http://127.0.0.1:{port}/mcp',json.dumps({
        'jsonrpc':'2.0','id':'roundtrip','method':method,'params':params or {}}).encode(),
        {'Content-Type':'application/json'})
    with urllib.request.urlopen(req,timeout=12) as res:
        result=json.load(res)
    assert result['id']=='roundtrip',result
    return result

def tool(name,args=None,failed=False):
    r=rpc('tools/call',{'name':name,'arguments':args or {}})['result']
    assert r['isError']==failed,name
    print(name,'expected rejection' if failed else 'OK')
    if not failed:return json.loads(r['content'][0]['text'])

p=subprocess.Popen([sys.argv[1],str(port)],stdin=subprocess.PIPE,stdout=subprocess.PIPE)
try:
    assert p.stdout.readline().strip()==b'ready'
    print(rpc('initialize')['result']['serverInfo'])
    assert 'result' in rpc('ping')
    assert 'error' in rpc('unknown')
    tools=rpc('tools/list')['result']['tools']
    assert len(tools)==len({t['name'] for t in tools})
    print('desktop tools',len(tools))
    assert {'pc_target_motion','pc_tune_start','pc_tune_status','pc_tune_stop'} <= {t['name'] for t in tools}
    assert 'mixed' in str(next(t for t in tools if t['name']=='pc_tune_start'))
    tool('pc_target_motion',{'pattern':'bogus'},True)
    tool('pc_target_motion',{'pattern':'wall','amplitude':401},True)
    tool('pc_target_motion',{'pattern':'turn','speed':0},True)
    tool('pc_tune_start',{'durationMs':100.5},True)
    assert not tool('pc_tune_status')['running']
    assert tool('pc_phone_connect',{'host':sys.argv[2],'token':os.environ.get('AIM_MCP_TOKEN','')})['tools']>=37
    v=tool('pc_phone_call',{'name':'app_status'})['result']
    print('phone',v['version'],v['foreground'])
    print('mouse',tool('pc_mouse_status')['result']['kind'])
    tool('pc_phone_call',{'name':'missing_tool'},True)
    assert tool('pc_status')['serverRunning']
    # Stop must interrupt a pending read before destroying the automation object.
    sock=socket.create_connection(('127.0.0.1',port))
    time.sleep(.1)
finally:
    p.stdin.write(b'\n')
    p.stdin.close()
    try:p.wait(timeout=3)
    except subprocess.TimeoutExpired:
        p.kill()
        raise
    assert p.returncode==0
print('shutdown OK')
