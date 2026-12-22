// Setup + control page served by the ESP32 at http://<ip>/ (hotspot 192.168.4.1 for first setup).
#pragma once
#include <pgmspace.h>

static const char INDEX_HTML[] PROGMEM = R"HTML(<!doctype html>
<html lang="de"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Berbel 751A</title>
<style>
:root{--bg:#f4f5f7;--card:#fff;--fg:#1d2330;--mut:#6b7280;--line:#e2e5ea;--acc:#2563eb;--on:#16a34a;--blink:#f59e0b;--off:#c9ced6;--bad:#dc2626}
@media(prefers-color-scheme:dark){:root{--bg:#111418;--card:#1b2027;--fg:#e6e9ee;--mut:#9aa3af;--line:#2b323c;--acc:#60a5fa;--off:#3a424d}}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--fg);font:15px/1.4 system-ui,-apple-system,Segoe UI,Roboto,sans-serif}
main{max-width:760px;margin:0 auto;padding:16px}
h1{font-size:20px;margin:0 0 12px}h2{font-size:14px;margin:0 0 10px;color:var(--mut);font-weight:600;text-transform:uppercase;letter-spacing:.04em}
.card{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:14px;margin-bottom:12px}
.stat{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:8px}
.stat div{font-size:13px;color:var(--mut)}.stat b{display:block;font-size:15px;color:var(--fg)}
.ok{color:var(--on)!important}.bad{color:var(--bad)!important}.warn{color:var(--blink)!important}
.keys{display:grid;grid-template-columns:repeat(auto-fill,minmax(110px,1fr));gap:8px}
button{font:inherit;border:1px solid var(--line);background:var(--bg);color:var(--fg);border-radius:10px;padding:12px 8px;cursor:pointer;position:relative}
button:active{transform:scale(.97)}button:disabled{opacity:.45;cursor:not-allowed}
.key .dot{position:absolute;top:6px;right:6px;width:10px;height:10px;border-radius:50%;background:var(--off)}
.dot.on{background:var(--on)}.dot.blink{background:var(--blink);animation:b 1s steps(2) infinite}@keyframes b{50%{opacity:.2}}
.row{display:flex;flex-wrap:wrap;gap:8px;align-items:center}
input{font:inherit;padding:10px;border:1px solid var(--line);border-radius:10px;background:var(--bg);color:var(--fg);width:90px}
#msg{position:fixed;left:0;right:0;bottom:0;background:var(--card);border-top:1px solid var(--line);padding:6px 16px;margin:0;z-index:5}main{padding-bottom:48px}
details>summary{cursor:pointer;font-weight:600;color:var(--mut);text-transform:uppercase;letter-spacing:.04em;font-size:14px}.card h3{font-size:13px;margin:14px 0 6px}
ol{margin:8px 0 0;padding-left:20px}a{color:var(--acc)}.ban{border-color:var(--acc)}pre{font:12px/1.35 ui-monospace,Consolas,monospace;overflow:auto;margin:6px 0 0}
#log{font:12px/1.35 ui-monospace,Consolas,monospace;height:260px;overflow:auto;white-space:pre-wrap;background:var(--bg);border-radius:8px;padding:8px;margin:0}
.mut{color:var(--mut);font-size:13px}#msg{min-height:1.4em}
</style></head><body><main>
<h1>Berbel Fernbedienung BFB 5 (751A) <small class="mut" id="ver"></small></h1>
<div class="card ban" id="setup" hidden><h2>Einrichtung</h2>
<p class="mut" style="margin-top:0">WLAN eintragen. Der ESP startet danach neu und ist im Heimnetz unter seiner neuen IP / berbel-751a.local erreichbar.</p>
<div class="row">SSID <input id="sssid" maxlength="32" style="width:12em"> Passwort <input id="spass" type="password" maxlength="63" style="width:12em">
<button onclick="wifiSave('sssid','spass')">Speichern</button></div></div>
<div class="card"><h2>Status</h2><div class="stat" id="stat"></div></div>
<div class="card"><h2>Tasten</h2><div class="keys" id="keys"></div></div>
<div class="card"><h2>Haube koppeln</h2><div class="row">
<button onclick="if(confirm('Kopplungsmodus für die HAUBE starten? Die Verbindung zur Haube wird getrennt und das WLAN 2 min pausiert.'))post('/api/pairing')">Haube koppeln (2 min)</button>
<button onclick="if(confirm('Gespeicherte Kopplung wirklich löschen? Die Haube muss danach neu gekoppelt werden.'))post('/api/unpair')">Kopplung löschen</button></div>
<ol class="mut"><li>Haube nach oben fahren. ESP32 möglichst nah an der Haube. Die bisherige Fernbedienung darf nicht verbunden sein (anderen ESP32 vom Strom nehmen, Original ein paar Minuten liegen lassen).</li><li>"Haube koppeln" drücken. Die blaue LED blinkt, WLAN und diese Seite sind 2 min weg.</li><li>Nach ca. 1 min die Seite neu laden. Geklappt, wenn im Status "Haube (BLE): verbunden" steht.</li></ol><p class="mut">Klappt es nicht: wiederholen und innerhalb der 2 min die Haube über die Sicherung aus-, nach ein paar Sekunden wieder einschalten. <a href="https://github.com/derFrink/Berbel-Bridge-BFB5/blob/main/firmware/README.md#koppeln" target="_blank">Ausführliche Anleitung</a></p></div>
<div class="card"><h2>Original-Fernbedienung</h2><div class="stat" id="fbstat"></div>
<div class="row" style="margin-top:10px">
<button onclick="post('/api/fb?pair=1')">FB koppeln (2 min)</button>
<button id="fbon" onclick="if(S)post('/api/fb?on='+(S.fb.on?0:1))">FB-Link …</button>
<button onclick="if(confirm('Kopplung der Fernbedienung löschen?'))post('/api/fb?unpair=1')">FB-Kopplung löschen</button></div>
<ol class="mut"><li>Zuerst die Haube koppeln (oben). Die Fernbedienung nah an den ESP32 halten, am besten unter 1 m.</li><li>"FB koppeln" drücken. Der ESP32 sucht 2 min, Haube und WLAN bleiben verbunden.</li><li>An der Fernbedienung "1" und "P" gleichzeitig länger als 3 s halten.</li><li>Nach wenigen Sekunden steht hier "Link: verbunden" mit Adresse und Akkustand.</li></ol><p class="mut">Im Leerlauf trennt die Fernbedienung von selbst, um Akku zu sparen. Das ist normal, der nächste Tastendruck verbindet wieder. Eine neue Kopplung ersetzt die alte.</p><p class="mut" id="fbatt"></p></div>
<div class="card"><h2>Einstellungen</h2>
<h3>WLAN</h3><div class="row">SSID <input id="wssid" maxlength="32" style="width:12em"> Passwort <input id="wpass" type="password" maxlength="63" placeholder="unverändert" style="width:12em">
<button onclick="wifiSave('wssid','wpass')">Speichern</button></div>
<h3>MQTT</h3><div class="row">
Host <input id="mqh" maxlength="63" style="width:11em"> Port <input id="mqp" type="number" min="1" max="65535" style="width:6em">
Benutzer <input id="mqu" maxlength="47" style="width:9em"> Passwort <input id="mqw" type="password" maxlength="63" placeholder="unverändert" style="width:9em">
<button onclick="mqSave()">Speichern</button> <button id="mq" onclick="toggleMqtt()">MQTT …</button></div>
<p class="mut">Gilt sofort. Leeres Passwortfeld lässt das gespeicherte Passwort unverändert. Ohne MQTT kommen keine Befehle von Home Assistant an.</p>
<h3>Firmware-Update</h3><div class="row"><input id="fw" type="file" accept=".bin" style="width:auto"><button onclick="upd()">Hochladen</button></div>
<p class="mut" id="fwmsg">Datei firmware.bin wählen. Die Verbindung zur Haube bricht dabei kurz ab, der ESP startet neu.</p>
<h3>Werksreset</h3><div class="row"><button class="bad" onclick="reset()">Werksreset</button></div>
<p class="mut">Löscht WLAN, MQTT, Haube- und FB-Kopplung und alle Einstellungen.</p></div>
<div class="card"><details><summary>Experte</summary>
<h3>Weitere Status-Werte</h3><div class="stat" id="estat"></div>
<h3>Rohcode senden</h3><div class="row">
<input id="code" placeholder="3A" maxlength="2"><input id="hold" type="number" value="100" min="1" max="5000"> ms
<button onclick="raw()">Senden</button></div>
<h3>Wiederverbindung der Haube</h3><div class="row">
<select id="adv" style="font:inherit;padding:10px;border-radius:10px"><option value="0">0 normal</option><option value="1">1 Flags 0x06</option><option value="2">2 gerichtet (langsam)</option><option value="3">3 Flags 0x05</option><option value="4">4 Schnellruf (wie Original)</option></select>
<button onclick="post('/api/advmode?m='+$('adv').value)">Modus setzen</button>
<button onclick="if(confirm('Verbindung zur Haube jetzt trennen, um die Wiederverbindung zu messen?'))post('/api/drop')">Test: Haube trennen</button></div>
<p class="mut">Advertising, solange die Haube nicht verbunden ist. Modus 4 ruft die Haube wie die Original-Fernbedienung nach einem Tastendruck.</p>
<pre id="reconn"></pre>
<h3>BLE-Abbrüche</h3><pre id="drops"></pre>
<h3>FB-Scan</h3><div class="row">
<select id="fbmode" style="font:inherit;padding:10px;border-radius:10px"><option value="0">Scan, dann Connect</option><option value="1">Direkt-Connect</option></select>
Fenster <input id="fbwin" type="number" min="3"> Intervall <input id="fbitvl" type="number" min="3"> ms
<button onclick="post(`/api/fb?mode=${$('fbmode').value}&win=${$('fbwin').value}&itvl=${$('fbitvl').value}`)">Setzen</button></div>
<pre id="wakes"></pre>
<h3>Log</h3><pre id="log"></pre></details></div>
<p id="msg" class="mut"></p>
</main><script>
const K=[["Ein/Aus",0x66,-1],["Stufe 1",0x3A,0],["Stufe 2",0x3B,1],["Stufe 3",0x3C,2],["Power (P)",0x3D,3],
["Licht oben",0x4B,8],["Licht unten",0x4E,9],["Hoch",0x52,10],["Runter",0x51,11],
["Nachlauf",0x41,7],["Umluft",0x3F,5],["Sync",0x3E,4],["Multi",0x40,6]];
const $=id=>document.getElementById(id);let S=null,seq=0;
$("keys").innerHTML=K.map(k=>`<button class="key" onclick="key(${k[1]})">${k[0]}${k[2]>=0?`<span class="dot" id="d${k[2]}"></span>`:""}</button>`).join("");
function msg(t){$("msg").textContent=t}
async function post(u){try{const r=await fetch(u,{method:"POST"});msg(await r.text())}catch(e){msg("ESP32 nicht erreichbar")}}
function key(c,h){post(`/api/key?c=${c.toString(16)}${h?`&hold=${h}`:""}`)}
function raw(){const c=parseInt($("code").value,16);if(!(c>=1&&c<=255)){msg("Code 01-FF eingeben");return}key(c,+$("hold").value||100)}
function mqSave(){const w=$("mqw").value;post(`/api/mqttcfg?host=${encodeURIComponent($("mqh").value)}&port=${$("mqp").value}&user=${encodeURIComponent($("mqu").value)}`+(w?`&pass=${encodeURIComponent(w)}`:""));$("mqw").value=""}
function wifiSave(a,b){const v=$(a).value.trim(),w=$(b).value;if(!v){msg("SSID eingeben");return}if(confirm("WLAN speichern? Der ESP startet neu."))post(`/api/wifi?ssid=${encodeURIComponent(v)}`+(w?`&pass=${encodeURIComponent(w)}`:""));$(b).value=""}
async function upd(){const f=$("fw").files[0];if(!f){$("fwmsg").textContent="Erst eine .bin-Datei wählen";return}if(!confirm("Firmware hochladen? Die Verbindung zur Haube bricht kurz ab, der ESP startet neu."))return;
const d=new FormData();d.append("fw",f,f.name);$("fwmsg").textContent="Lädt hoch…";try{const r=await fetch("/api/update",{method:"POST",body:d});$("fwmsg").textContent=await r.text()}catch(e){$("fwmsg").textContent="Keine Antwort – der ESP startet evtl. neu, Seite in 1 min neu laden"}}
function reset(){if(confirm("WERKSRESET: WLAN, MQTT, Haube- und FB-Kopplung und alle Einstellungen werden gelöscht. Der ESP startet danach im Einrichtungs-Hotspot. Wirklich?"))post("/api/reset")}
function toggleMqtt(){if(S)post(`/api/mqtt?on=${S.mqtt_enabled?0:1}`)}
const cls=(v,good)=>v?(good?"ok":"warn"):"bad";
function stat(){if(!S)return;const s=S,fb=s.fb||{};$("ver").textContent=s.version?"v"+s.version:"";$("setup").hidden=!s.ap;
const c=[["Haube (BLE)",s.ble?"verbunden":"getrennt",cls(s.ble,1)],["RSSI",s.ble?s.rssi+" dBm":"–",""],
["Lüfter",s.fan,""],["Licht oben / unten",(s.light_up?"an":"aus")+" / "+(s.light_down?"an":"aus"),""],
["Nachlauf",s.nachlauf?"an":"aus",""],["Lift",s.lift,""],
["MQTT",s.mqtt_enabled?(s.mqtt?"verbunden":"getrennt"):"abgeschaltet",s.mqtt_enabled?cls(s.mqtt,1):"warn"],
["WLAN",(s.wifi_ssid?s.wifi_ssid+", ":"")+s.wifi_rssi+" dBm, "+s.ip,""],["Laufzeit",Math.floor(s.uptime/60)+" min",""],
["Fernbedienung",fb.conn?"verbunden":"getrennt",fb.conn?"ok":""],["FB-Akku",fb.battery>=0?fb.battery+" %":"–",""]];
$("stat").innerHTML=c.map(x=>`<div>${x[0]}<b class="${x[2]}">${x[1]}</b></div>`).join("");
const e=[["Kopplungsmodus",s.pairing?"aktiv":"aus",s.pairing?"warn":""],["Kopplungen",s.bonds,""],["LED-Report",s.raw||"–",""],["Warteschlange",s.queue,""],
["Letzter Befehl",s.cmd_result||"–",/: ok|schon so/.test(s.cmd_result||"")?"ok":s.cmd_result?"warn":""],
["Letzter Neustart",s.reset,/ABSTURZ|BROWNOUT/.test(s.reset)?"bad":""],["Freier Speicher",Math.round(s.heap/1024)+" kB",""],
["Keep-Alives gesendet",s.keepalive,""],["BLE-Abbrüche seit Start",s.drops?s.drops+" (zuletzt vor "+Math.round(s.drop_ago/60)+" min)":"keine",s.drops?"warn":"ok"]];
if(s.drops){const r=(s.drop_log||[]).slice(-1)[0];e.push(["Letzter Abbruch",s.drop_code+" "+s.drop_text+"; Verbindung hielt "+s.drop_link+" s, "+s.drop_silence+" s nach letzter LED-Meldung"+(r?"; RSSI "+r[4]+" dBm (min "+r[5]+"), WLAN "+r[6]+" dBm, letzte Sendung vor "+r[7]+" s, LED "+r[8]:""),""])}
$("estat").innerHTML=e.map(x=>`<div>${x[0]}<b class="${x[2]}">${x[1]}</b></div>`).join("");
const dl=s.drop_log||[];
$("drops").textContent=!dl.length?"keine":"Laufzeit Code  Verb.s Still.s BLE/min dBm WLAN  TX vor s LED\n"+dl.map(r=>[(Math.floor(r[0]/60)+" min").padStart(8),r[1].padEnd(5),String(r[2]).padStart(6),String(r[3]).padStart(7),(r[4]+"/"+r[5]).padStart(11),String(r[6]).padStart(5),String(r[7]).padStart(8),r[8]].join(" ")).join("\n");
for(let i=0;i<12;i++){const d=$("d"+i);if(d)d.className="dot"+(s.leds[i]==2?" on":s.leds[i]==3?" blink":"")}
$("mq").textContent=s.mqtt_enabled?"MQTT abschalten":"MQTT einschalten";
{const a=document.activeElement;if(a!==$("wssid")&&a!==$("wpass"))$("wssid").value=s.wifi_ssid||"";if(a!==$("mqh")&&a!==$("mqp")&&a!==$("mqu")&&a!==$("mqw")){$("mqh").value=s.mq_host;$("mqp").value=s.mq_port;$("mqu").value=s.mq_user}}
const rl=s.reconn_log||[];$("reconn").textContent=rl.length?"Laufzeit  wieder da nach  Modus\n"+rl.map(r=>[(Math.floor(r[0]/60)+" min").padStart(8),((r[1]/1000).toFixed(1)+" s").padStart(14),"  "+r[2]+(r[3]?" (Schnellruf)":"")].join(" ")).join("\n"):"noch keine Trennung seit dem Start";
if(document.activeElement!==$("adv"))$("adv").value=s.advmode;
if(s.fb){const f=s.fb;$("fbstat").innerHTML=[["Link",f.on?f.state:"aus",f.conn?"ok":f.on?"":"warn"],["Adresse",f.addr||"–",""],
["RSSI",f.conn?f.rssi+" dBm":"–",""],["Akku",f.battery>=0?f.battery+" %":"–",""]]
.map(x=>`<div>${x[0]}<b class="${x[2]}">${x[1]}</b></div>`).join("");$("fbon").textContent=f.on?"FB-Link aus":"FB-Link an";
const a=document.activeElement;if(a!==$("fbwin")&&a!==$("fbitvl")&&a!==$("fbmode")){$("fbwin").value=f.win;$("fbitvl").value=f.itvl;$("fbmode").value=f.mode}
const w=f.wake_log||[];$("wakes").textContent=w.length?"Laufzeit  Adv-Typ    RSSI  Anz  Adv>Con Con>Enc Enc>Taste Taste Ber. Verb.s Grund\n"+w.map(r=>[(Math.floor(r[0]/60)+":"+String(r[0]%60).padStart(2,"0")).padStart(8),r[1].padEnd(10),String(r[2]).padStart(4),String(r[3]).padStart(4),String(r[4]).padStart(8),String(r[5]).padStart(7),String(r[6]).padStart(9),r[7].padStart(5),String(r[8]).padStart(4),String(r[9]).padStart(6),r[10]].join(" ")).join("\n"):"";
$("fbatt").textContent=f.att?"ATT: "+f.att+" | Chr: "+f.chr:""}
document.querySelectorAll(".key").forEach(b=>b.disabled=!s.ble)}
async function poll(){try{S=await(await fetch("/api/state")).json();stat();
const l=await(await fetch("/api/log?since="+seq)).json();if(l.lines.length){const el=$("log"),end=el.scrollTop+el.clientHeight>=el.scrollHeight-20;
el.textContent+=l.lines.join("\n")+"\n";if(el.textContent.length>40000)el.textContent=el.textContent.slice(-30000);if(end)el.scrollTop=el.scrollHeight}seq=l.seq}
catch(e){$("stat").innerHTML='<div>Verbindung<b class="bad">ESP32 nicht erreichbar (WLAN evtl. kurz pausiert)</b></div>'}}
poll();setInterval(poll,3000);
</script></body></html>)HTML";
