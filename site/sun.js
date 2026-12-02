// Draws the turning halftone sunburst behind the hero. Without WebGL the hero keeps its flat gold.
(function(){
const cv=document.getElementById('sun'),hero=document.getElementById('top'),gl=cv.getContext('webgl'),still=matchMedia('(prefers-reduced-motion:reduce)').matches;
if(gl){
const sh=(t,s)=>{const o=gl.createShader(t);gl.shaderSource(o,s);gl.compileShader(o);if(!gl.getShaderParameter(o,gl.COMPILE_STATUS))console.error(gl.getShaderInfoLog(o));return o},p=gl.createProgram();
gl.attachShader(p,sh(gl.VERTEX_SHADER,'attribute vec2 a;void main(){gl_Position=vec4(a,0.,1.);}'));
gl.attachShader(p,sh(gl.FRAGMENT_SHADER,`precision highp float;uniform vec2 r,c,m;uniform float t,s,R;void main(){
vec2 q=vec2(gl_FragCoord.x,r.y-gl_FragCoord.y)/s;vec2 d=q-c;float L=length(d),a=atan(d.y,d.x);
vec3 gold=vec3(.984,.702,.141),deep=vec3(.965,.6,.1),red=vec3(.95,.314,.118),cream=vec3(1.,.957,.855);
float ray=smoothstep(-.012,.012,sin(a*13.+t*.16));vec3 col=mix(gold,deep,ray*.8);
vec2 g=vec2(q.x*.866-q.y*.5,q.x*.5+q.y*.866)/13.;vec2 cell=fract(g)-.5;
float sw=sin(L*.011-t*1.1)*.5+.5;
float k=smoothstep(R*1.15,R*4.,L)*.2*(.6+.4*sw)+.4*exp(-pow(distance(q,m)/120.,2.));
col=mix(col,red,1.-smoothstep(k-.05,k+.05,length(cell)));
col=mix(col,cream,1.-smoothstep(0.,2.,L-R));col=mix(col,vec3(.024,.16,.12),1.-smoothstep(3.,5.,abs(L-R)));gl_FragColor=vec4(col,1.);}`));
gl.linkProgram(p);gl.useProgram(p);gl.bindBuffer(gl.ARRAY_BUFFER,gl.createBuffer());gl.bufferData(gl.ARRAY_BUFFER,new Float32Array([-1,-1,3,-1,-1,3]),gl.STATIC_DRAW);
const la=gl.getAttribLocation(p,'a');gl.enableVertexAttribArray(la);gl.vertexAttribPointer(la,2,gl.FLOAT,false,0,0);
const u={};['r','c','m','t','s','R'].forEach(n=>u[n]=gl.getUniformLocation(p,n));let mx=-999,my=-999,tx=-999,ty=-999,vis=true;
const draw=n=>{const s=Math.min(devicePixelRatio||1,1.5),w=hero.clientWidth*s|0,h=hero.clientHeight*s|0;if(cv.width!==w||cv.height!==h){cv.width=w;cv.height=h;gl.viewport(0,0,w,h)}
mx+=(tx-mx)*.12;my+=(ty-my)*.12;const a=hero.getBoundingClientRect(),b=document.querySelector('.hr').getBoundingClientRect();
gl.uniform2f(u.r,w,h);gl.uniform1f(u.s,s);gl.uniform1f(u.R,b.width*.6);gl.uniform2f(u.c,b.left-a.left+b.width/2,b.top-a.top+b.height*.45);gl.uniform2f(u.m,mx,my);gl.uniform1f(u.t,still?0:n/1000);gl.drawArrays(gl.TRIANGLES,0,3)};
hero.addEventListener('pointermove',e=>{const b=hero.getBoundingClientRect();tx=e.clientX-b.left;ty=e.clientY-b.top;if(mx<-900){mx=tx;my=ty}});
new IntersectionObserver(e=>vis=e[0].isIntersecting).observe(hero);
if(still){new ResizeObserver(()=>draw(0)).observe(hero)}else{const f=n=>{if(vis)draw(n);requestAnimationFrame(f)};requestAnimationFrame(f)}
}
})();
