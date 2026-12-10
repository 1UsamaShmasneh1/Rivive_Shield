import {mkdir,copyFile} from 'node:fs/promises';
import {build} from 'esbuild';
await mkdir('dist',{recursive:true});
for (const path of ['index.html','style.css']) await copyFile(path,'dist/'+path);
await build({entryPoints:['client.jsx'],bundle:true,outfile:'dist/client.js',format:'esm',minify:true,jsx:'automatic',define:{'process.env.NODE_ENV':JSON.stringify('production')}});
