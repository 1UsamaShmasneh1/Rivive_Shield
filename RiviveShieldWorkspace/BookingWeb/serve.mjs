// Loopback-only review server. This is not a production deployment.
import {createServer} from 'node:http';
import {readFile} from 'node:fs/promises';

const port=(arg,allowZero=false)=>{
  if (!/^\d+$/.test(arg??'')) throw new Error('Expected a TCP port.');
  const n=Number(arg);
  if (!Number.isInteger(n)||n<(allowZero?0:1)||n>65535) throw new Error('Invalid TCP port.');
  return n;
};
const [backendArg,uiArg='5173']=process.argv.slice(2);
const backend=port(backendArg), ui=port(uiArg,true);
if (backend===ui) throw new Error('Use different frontend and backend ports.');
const assets=new Map();
for (const [url,filename,type] of [
  ['/','index.html','text/html; charset=utf-8'],
  ['/client.js','client.js','text/javascript; charset=utf-8'],
  ['/style.css','style.css','text/css; charset=utf-8']
]) assets.set(url,[await readFile(new URL('./dist/'+filename,import.meta.url)),type]);

const server=createServer(async(req,res)=>{
  const send=(status,body,type='application/json')=>{
    res.writeHead(status,{'Content-Type':type,'Cache-Control':'no-store','X-Content-Type-Options':'nosniff'});
    res.end(body);
  };
  const error=(status,code)=>send(status,JSON.stringify({error:{code}}));
  const host='127.0.0.1:'+server.address().port;
  try {
    if (req.headers.host!==host) return error(403,'INVALID_LOCAL_HOST');
    if (req.method==='GET'&&assets.has(req.url)) return send(200,...assets.get(req.url));
    const post=req.method==='POST'&&req.url==='/api/bookings';
    const get=req.method==='GET'&&['/api/bookings','/api/rooms'].includes(req.url);
    if (!post&&!get) return error(404,'NOT_FOUND');
    let body;
    if (post) {
      if (req.headers.origin!=='http://'+host) return error(403,'LOCAL_ORIGIN_REQUIRED');
      if (req.headers['content-type']?.split(';')[0].trim().toLowerCase()!=='application/json') return error(415,'JSON_REQUIRED');
      const chunks=[];
      let length=0;
      for await (const chunk of req.iterator({destroyOnReturn:false})) {
        length+=chunk.length;
        if (length>8192) { req.resume();return error(413,'BODY_TOO_LARGE'); }
        chunks.push(chunk);
      }
      body=Buffer.concat(chunks);
    }
    const remote=await fetch('http://127.0.0.1:'+backend+req.url,{method:req.method,body,headers:post?{'Content-Type':'application/json'}:{},redirect:'error',signal:AbortSignal.timeout(8000)});
    send(remote.status,Buffer.from(await remote.arrayBuffer()),remote.headers.get('content-type')??'application/json');
  } catch {
    if (!res.headersSent) error(502,'LOCAL_BACKEND_UNAVAILABLE');
    else res.destroy();
  }
});
server.requestTimeout=10000;
server.listen(ui,'127.0.0.1',()=>console.log('RIVIVE_UI=http://127.0.0.1:'+server.address().port));
