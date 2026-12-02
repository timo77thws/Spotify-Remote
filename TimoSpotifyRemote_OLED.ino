/*
  Timo's Spotify-Remote – C3-Mini
  by Timo Klug

  Was die App macht:
  - WLAN-Einrichtung ueber den WiFiManager (Netzwerk "Timo-Spotify")
  - Webseite am Handy: aktueller Song mit Cover, Fortschrittsbalken,
    Play/Pause, vor/zurueck und Lautstaerke
  - BOOT-Taste am Board = Play/Pause
  - OLED-Display: Songtitel + Interpret als Lauftext, Fortschritt, Zeit
  - Spotify-Zugangsdaten werden NICHT im Code gespeichert, sondern im
    Browser am Board eingegeben und intern im Flash abgelegt.
    -> Die .bin-Datei kann gefahrlos veroeffentlicht werden.

  Benoetigte Bibliotheken (Arduino IDE -> Bibliotheksverwalter):
  - "WiFiManager" von tzapu
  - "ArduinoJson" von Benoit Blanchon (Version 7)
  - "Adafruit SSD1306" und "Adafruit GFX Library" von Adafruit

  Display: LOLIN OLED-Shield 0,66" (64x48, I2C, SDA=GPIO8, SCL=GPIO10)

  Voraussetzung: Spotify Premium + App auf developer.spotify.com
  mit der Redirect-URI  http://127.0.0.1:8888/callback

  Tipp: BOOT-Taste beim Einstecken gedrueckt halten und nach dem Start
  weitere 3 Sekunden halten -> gespeichertes WLAN wird geloescht.
*/

#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <base64.h>
#include <WiFiManager.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// ---------- Einstellungen ----------
const char* AP_NAME      = "Timo-Spotify";
const int   TASTER_PIN     = 9;
const char* REDIRECT_URI = "http://127.0.0.1:8888/callback";
const char* SCOPES       = "user-read-playback-state%20user-modify-playback-state%20user-read-currently-playing";

WebServer   server(80);
Preferences prefs;

String clientId, clientSecret, refreshToken;
String accessToken;
unsigned long tokenAblauf = 0;
String letzterFehler = "";

String nowJson = "{\"ok\":false,\"msg\":\"Noch keine Daten\"}";
unsigned long nowZeit = 0;
bool istAmSpielen = false;

// ---------- OLED (LOLIN 0.66" Shield, 64x48, I2C) ----------
const int OLED_SDA  = 8;
const int OLED_SCL  = 10;
const int OLED_ADDR = 0x3C;
Adafruit_SSD1306 display(64, 48, &Wire, -1);
bool displayOk = false;

// Daten fuer die Anzeige
String anzTitel = "", anzKuenstler = "";
long   anzFortschritt = 0, anzDauer = 0;
unsigned long anzStand = 0;
int    anzStatus = 0;          // 0 = startet, 1 = nichts laeuft, 2 = Song, 3 = Fehler/Setup
int    scrollPos = 0;
unsigned long ipAnzeigenBis = 0;
unsigned long letzterFrame = 0;

// ======================================================================
//  Hilfsfunktionen
// ======================================================================
String urlEncode(const String& s) {
  String out;
  const char* hex = "0123456789ABCDEF";
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += c;
    } else {
      out += '%';
      out += hex[(c >> 4) & 0x0F];
      out += hex[c & 0x0F];
    }
  }
  return out;
}

String htmlEscape(const String& s) {
  String out;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '<') out += "&lt;";
    else if (c == '>') out += "&gt;";
    else if (c == '&') out += "&amp;";
    else if (c == '"') out += "&quot;";
    else out += c;
  }
  return out;
}

// ======================================================================
//  Spotify: Tokens
// ======================================================================
bool tokenAnfordern(const String& body) {
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(10000);
  if (!http.begin(client, "https://accounts.spotify.com/api/token")) {
    letzterFehler = "Verbindung zu Spotify fehlgeschlagen";
    return false;
  }
  http.addHeader("Content-Type", "application/x-www-form-urlencoded");
  http.addHeader("Authorization", "Basic " + base64::encode(clientId + ":" + clientSecret));

  int code = http.POST(body);
  String resp = http.getString();
  http.end();

  if (code != 200) {
    letzterFehler = "Spotify-Login fehlgeschlagen (HTTP " + String(code) + "): " + resp;
    Serial.println(letzterFehler);
    return false;
  }

  JsonDocument doc;
  if (deserializeJson(doc, resp)) {
    letzterFehler = "Antwort von Spotify nicht lesbar";
    return false;
  }

  accessToken = doc["access_token"] | "";
  int laufzeit = doc["expires_in"] | 3600;
  tokenAblauf = millis() + (unsigned long)(laufzeit - 60) * 1000UL;

  const char* neuerRefresh = doc["refresh_token"];
  if (neuerRefresh && strlen(neuerRefresh) > 0) {
    refreshToken = neuerRefresh;
    prefs.putString("refresh", refreshToken);
  }
  letzterFehler = "";
  return accessToken.length() > 0;
}

bool tokenGueltig() {
  if (refreshToken.isEmpty()) return false;
  if (accessToken.length() > 0 && (long)(tokenAblauf - millis()) > 0) return true;
  return tokenAnfordern("grant_type=refresh_token&refresh_token=" + urlEncode(refreshToken));
}

// ======================================================================
//  Spotify: API-Aufrufe
// ======================================================================
int spotifyRequest(const char* methode, const String& pfad, String* antwort) {
  if (!tokenGueltig()) return -1;

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(8000);
  if (!http.begin(client, "https://api.spotify.com" + pfad)) return -2;
  http.addHeader("Authorization", "Bearer " + accessToken);

  int code;
  if (strcmp(methode, "GET") == 0) {
    code = http.GET();
  } else {
    http.addHeader("Content-Length", "0");
    code = http.sendRequest(methode, (uint8_t*)nullptr, 0);
  }

  if (antwort && code > 0) *antwort = http.getString();
  http.end();

  if (code == 401) tokenAblauf = 0;   // Token abgelaufen -> beim naechsten Mal erneuern
  return code;
}

void nowAktualisieren() {
  String resp;
  int code = spotifyRequest("GET", "/v1/me/player?market=from_token", &resp);

  JsonDocument out;
  JsonDocument doc;   // ausserhalb des if, damit die Texte bis zum Serialisieren gueltig bleiben
  if (code == 200) {
    JsonDocument filter;
    filter["is_playing"] = true;
    filter["progress_ms"] = true;
    filter["device"]["name"] = true;
    filter["device"]["volume_percent"] = true;
    filter["item"]["name"] = true;
    filter["item"]["duration_ms"] = true;
    filter["item"]["artists"][0]["name"] = true;
    filter["item"]["album"]["images"][0]["url"] = true;

    DeserializationError err = deserializeJson(doc, resp, DeserializationOption::Filter(filter));
    if (err) {
      out["ok"] = false;
      out["msg"] = "Antwort nicht lesbar";
    } else {
      istAmSpielen = doc["is_playing"] | false;

      String kuenstler;
      for (JsonObject a : doc["item"]["artists"].as<JsonArray>()) {
        if (kuenstler.length()) kuenstler += ", ";
        kuenstler += (const char*)(a["name"] | "");
      }

      JsonArray bilder = doc["item"]["album"]["images"];
      String cover = "";
      if (bilder.size() > 1)       cover = bilder[1]["url"] | "";
      else if (bilder.size() == 1) cover = bilder[0]["url"] | "";

      // fuer das OLED merken
      String neuerTitel = fuerDisplay(doc["item"]["name"] | "Unbekannt");
      if (neuerTitel != anzTitel) scrollPos = 0;
      anzTitel      = neuerTitel;
      anzKuenstler  = fuerDisplay(kuenstler);
      anzFortschritt = doc["progress_ms"] | 0;
      anzDauer      = doc["item"]["duration_ms"] | 0;
      anzStand      = millis();
      anzStatus     = 2;

      out["ok"]       = true;
      out["active"]   = true;
      out["playing"]  = istAmSpielen;
      out["title"]    = doc["item"]["name"] | "Unbekannt";
      out["artist"]   = kuenstler;
      out["cover"]    = cover;
      out["progress"] = doc["progress_ms"] | 0;
      out["duration"] = doc["item"]["duration_ms"] | 0;
      out["device"]   = doc["device"]["name"] | "";
      JsonVariant vol = doc["device"]["volume_percent"];
      if (vol.isNull()) out["volume"] = nullptr;
      else              out["volume"] = vol.as<int>();
    }
  } else if (code == 204) {
    istAmSpielen = false;
    anzStatus = 1;
    out["ok"] = true;
    out["active"] = false;
    out["msg"] = "Gerade läuft nichts. Starte Spotify auf deinem Handy oder Laptop.";
  } else if (code == -1) {
    anzStatus = 3;
    out["ok"] = false;
    out["msg"] = letzterFehler.length() ? letzterFehler : "Nicht mit Spotify verbunden";
  } else {
    anzStatus = 3;
    out["ok"] = false;
    out["msg"] = "Spotify-Fehler (HTTP " + String(code) + ")";
  }

  nowJson = "";
  serializeJson(out, nowJson);
  nowZeit = millis();
}

void spielzustandWechseln() {
  // Fortschritt einfrieren bzw. weiterlaufen lassen, damit das Display stimmt
  if (istAmSpielen) anzFortschritt += (long)(millis() - anzStand);
  anzStand = millis();
  istAmSpielen = !istAmSpielen;
}

int befehlSenden(const String& befehl, int wert) {
  if (befehl == "toggle") {
    return spotifyRequest("PUT", istAmSpielen ? "/v1/me/player/pause" : "/v1/me/player/play", nullptr);
  }
  if (befehl == "next") return spotifyRequest("POST", "/v1/me/player/next", nullptr);
  if (befehl == "prev") return spotifyRequest("POST", "/v1/me/player/previous", nullptr);
  if (befehl == "vol") {
    wert = constrain(wert, 0, 100);
    return spotifyRequest("PUT", "/v1/me/player/volume?volume_percent=" + String(wert), nullptr);
  }
  return 400;
}

// ======================================================================
//  Webseiten
// ======================================================================
const char CSS[] = R"rawliteral(
<style>
body{font-family:system-ui,sans-serif;margin:0;min-height:100vh;display:flex;align-items:center;
justify-content:center;background:linear-gradient(160deg,#121212,#1db954 140%);color:#fff}
.karte{background:rgba(255,255,255,.08);border-radius:24px;padding:24px;width:320px;
box-shadow:0 10px 30px rgba(0,0,0,.4);text-align:center}
h1{font-size:1.2rem;margin:0 0 12px}
p,li{font-size:.9rem;line-height:1.4;text-align:left;opacity:.9}
code{background:rgba(255,255,255,.15);padding:2px 6px;border-radius:6px;word-break:break-all}
input[type=text]{width:100%;box-sizing:border-box;padding:10px;border-radius:10px;border:none;margin:6px 0}
.btn,button{display:inline-block;padding:10px 18px;border-radius:999px;border:none;background:#1db954;
color:#000;font-weight:700;text-decoration:none;font-size:1rem;cursor:pointer;margin:6px 0}
.fuss{margin-top:16px;font-size:.75rem;opacity:.6}.fuss a{color:#fff}
.fehler{background:#c0392b;padding:8px;border-radius:10px;font-size:.85rem;word-break:break-word}
</style>)rawliteral";

String rahmen(const String& titel, const String& inhalt) {
  String h;
  h.reserve(3000 + inhalt.length());
  h += "<!DOCTYPE html><html lang='de'><head><meta charset='utf-8'>";
  h += "<meta name='viewport' content='width=device-width,initial-scale=1'>";
  h += "<title>" + titel + "</title>";
  h += CSS;
  h += "</head><body><div class='karte'>";
  h += inhalt;
  h += "<div class='fuss'>Timo's Spotify-Remote · by Timo Klug</div>";
  h += "</div></body></html>";
  return h;
}

String seiteEinrichtung() {
  String i;
  i += "<h1>🎧 Spotify einrichten (1/2)</h1>";
  i += "<ol>";
  i += "<li>Öffne <b>developer.spotify.com/dashboard</b> und klicke auf <b>Create app</b>.</li>";
  i += "<li>Als <b>Redirect URI</b> genau das eintragen:<br><code>" + String(REDIRECT_URI) + "</code></li>";
  i += "<li>Bei den APIs <b>Web API</b> anhaken und speichern.</li>";
  i += "<li>In den App-Einstellungen findest du <b>Client ID</b> und <b>Client Secret</b>.</li>";
  i += "</ol>";
  i += "<form method='POST' action='/setup'>";
  i += "<input type='text' name='id' placeholder='Client ID' required>";
  i += "<input type='text' name='secret' placeholder='Client Secret' required>";
  i += "<button type='submit'>Speichern</button></form>";
  return rahmen("Spotify einrichten", i);
}

String seiteVerbinden() {
  String authUrl = "https://accounts.spotify.com/authorize?client_id=" + urlEncode(clientId) +
                   "&response_type=code&redirect_uri=" + urlEncode(REDIRECT_URI) +
                   "&scope=" + String(SCOPES);
  String i;
  i += "<h1>🎧 Mit Spotify verbinden (2/2)</h1>";
  if (letzterFehler.length()) i += "<div class='fehler'>" + htmlEscape(letzterFehler) + "</div>";
  i += "<p><b>1.</b> Tippe auf den Knopf und melde dich bei Spotify an:</p>";
  i += "<a class='btn' href='" + authUrl + "' target='_blank'>Bei Spotify anmelden</a>";
  i += "<p><b>2.</b> Danach öffnet sich eine Seite, die <b>nicht lädt</b> (127.0.0.1…). Das ist richtig so! ";
  i += "Kopiere die <b>komplette Adresse</b> aus der Adresszeile und füge sie hier ein:</p>";
  i += "<form method='POST' action='/code'>";
  i += "<input type='text' name='url' placeholder='http://127.0.0.1:8888/callback?code=...' required>";
  i += "<button type='submit'>Verbinden</button></form>";
  i += "<p style='text-align:center'><a href='/reset' style='color:#fff'>Client ID / Secret ändern</a></p>";
  return rahmen("Mit Spotify verbinden", i);
}

const char PLAYER_HTML[] = R"rawliteral(
<!DOCTYPE html><html lang="de"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Timo's Spotify-Remote</title>
<style>
body{font-family:system-ui,sans-serif;margin:0;min-height:100vh;display:flex;align-items:center;
justify-content:center;background:linear-gradient(160deg,#121212,#1db954 140%);color:#fff}
.karte{background:rgba(255,255,255,.08);border-radius:24px;padding:24px;width:320px;
box-shadow:0 10px 30px rgba(0,0,0,.4);text-align:center}
#cover{width:260px;height:260px;border-radius:16px;object-fit:cover;background:#333;
box-shadow:0 8px 24px rgba(0,0,0,.5)}
#titel{font-size:1.25rem;font-weight:700;margin-top:16px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
#artist{opacity:.75;margin-top:4px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.bar{height:6px;background:rgba(255,255,255,.2);border-radius:3px;margin-top:18px;overflow:hidden}
#fort{height:100%;width:0;background:#1db954}
.zeiten{display:flex;justify-content:space-between;font-size:.75rem;opacity:.7;margin-top:4px}
.knoepfe{display:flex;justify-content:center;gap:18px;margin:14px 0}
.knoepfe button{width:56px;height:56px;border-radius:50%;border:none;font-size:1.4rem;
background:rgba(255,255,255,.15);color:#fff;cursor:pointer}
.knoepfe #pp{width:68px;height:68px;background:#1db954;color:#000;font-size:1.7rem}
#volBox{display:flex;align-items:center;gap:8px;font-size:1.1rem}
#vol{flex:1;accent-color:#1db954}
#geraet{font-size:.8rem;opacity:.7;margin-top:10px}
#msg{font-size:.85rem;margin-top:10px;color:#ffd54f;min-height:1em}
.fuss{margin-top:16px;font-size:.75rem;opacity:.6}.fuss a{color:#fff}
</style></head><body><div class="karte">
<img id="cover" alt="">
<div id="titel">Lade …</div>
<div id="artist"></div>
<div class="bar"><div id="fort"></div></div>
<div class="zeiten"><span id="pos">0:00</span><span id="dur">0:00</span></div>
<div class="knoepfe">
  <button onclick="cmd('prev')">⏮</button>
  <button id="pp" onclick="cmd('toggle')">▶</button>
  <button onclick="cmd('next')">⏭</button>
</div>
<div id="volBox">🔈<input type="range" id="vol" min="0" max="100"
  onchange="cmd('vol&v='+this.value)" oninput="volAktiv=true">🔊</div>
<div id="geraet"></div>
<div id="msg"></div>
<div class="fuss">Timo's Spotify-Remote · by Timo Klug<br><a href="/reset">Spotify trennen</a></div>
</div>
<script>
let dauer=0,pos=0,spielt=false,stand=Date.now(),volAktiv=false;
const $=id=>document.getElementById(id);
function fmt(ms){ms=Math.max(0,ms);const s=Math.floor(ms/1000);return Math.floor(s/60)+':'+String(s%60).padStart(2,'0');}
function msg(t){$('msg').textContent=t||'';}
async function laden(){
  try{
    const d=await (await fetch('/api/now')).json();
    if(!d.ok){msg(d.msg);return;}
    if(!d.active){$('titel').textContent='Nichts läuft';$('artist').textContent='';
      $('cover').removeAttribute('src');dauer=0;spielt=false;$('pp').textContent='▶';msg(d.msg);return;}
    msg('');
    $('titel').textContent=d.title;$('artist').textContent=d.artist;
    if(d.cover&&$('cover').src!==d.cover)$('cover').src=d.cover;
    pos=d.progress;dauer=d.duration;spielt=d.playing;stand=Date.now();
    $('pp').textContent=spielt?'⏸':'▶';
    $('geraet').textContent=d.device?('🔊 '+d.device):'';
    if(d.volume===null){$('volBox').style.display='none';}
    else{$('volBox').style.display='flex';if(!volAktiv)$('vol').value=d.volume;}
  }catch(e){msg('Board nicht erreichbar');}
}
function tick(){
  if(!dauer)return;
  const p=Math.min(dauer,pos+(spielt?Date.now()-stand:0));
  $('fort').style.width=(p/dauer*100)+'%';$('pos').textContent=fmt(p);$('dur').textContent=fmt(dauer);
}
async function cmd(c){
  try{
    const d=await (await fetch('/api/cmd?c='+c)).json();
    if(!d.ok)msg(d.msg);
  }catch(e){msg('Board nicht erreichbar');}
  volAktiv=false;setTimeout(laden,500);
}
laden();setInterval(laden,4000);setInterval(tick,500);
</script></body></html>
)rawliteral";

// ======================================================================
//  Web-Handler
// ======================================================================
void handleRoot() {
  if (clientId.isEmpty() || clientSecret.isEmpty()) {
    server.send(200, "text/html; charset=utf-8", seiteEinrichtung());
  } else if (refreshToken.isEmpty()) {
    server.send(200, "text/html; charset=utf-8", seiteVerbinden());
  } else {
    server.send(200, "text/html; charset=utf-8", PLAYER_HTML);
  }
}

void umleiten() {
  server.sendHeader("Location", "/");
  server.send(303);
}

void handleSetup() {
  clientId = server.arg("id");
  clientSecret = server.arg("secret");
  clientId.trim();
  clientSecret.trim();
  prefs.putString("id", clientId);
  prefs.putString("secret", clientSecret);
  letzterFehler = "";
  umleiten();
}

void handleCode() {
  String eingabe = server.arg("url");
  eingabe.trim();
  String code = eingabe;
  int start = eingabe.indexOf("code=");
  if (start >= 0) {
    start += 5;
    int ende = eingabe.indexOf('&', start);
    code = (ende >= 0) ? eingabe.substring(start, ende) : eingabe.substring(start);
  }

  bool ok = tokenAnfordern("grant_type=authorization_code&code=" + urlEncode(code) +
                           "&redirect_uri=" + urlEncode(REDIRECT_URI));
  if (ok && refreshToken.length()) {
    Serial.println("Mit Spotify verbunden!");
    nowZeit = 0;
  }
  umleiten();
}

void handleReset() {
  prefs.clear();
  clientId = clientSecret = refreshToken = accessToken = "";
  tokenAblauf = 0;
  letzterFehler = "";
  umleiten();
}

void handleNow() {
  if (millis() - nowZeit > 2000) nowAktualisieren();
  server.send(200, "application/json; charset=utf-8", nowJson);
}

void handleCmd() {
  String befehl = server.arg("c");
  int wert = server.arg("v").toInt();
  int code = befehlSenden(befehl, wert);

  JsonDocument out;
  if (code >= 200 && code < 300) {
    out["ok"] = true;
    if (befehl == "toggle") spielzustandWechseln();
  } else {
    out["ok"] = false;
    if (code == 404)      out["msg"] = "Kein aktives Gerät – öffne Spotify auf Handy oder Laptop.";
    else if (code == 403) out["msg"] = "Aktion nicht erlaubt (z. B. Lautstärke am Handy).";
    else if (code == -1)  out["msg"] = "Nicht mit Spotify verbunden.";
    else                  out["msg"] = "Fehler (HTTP " + String(code) + ")";
  }
  nowZeit = 0;   // beim naechsten Abruf frische Daten holen
  String antwort;
  serializeJson(out, antwort);
  server.send(200, "application/json; charset=utf-8", antwort);
}

// ======================================================================
//  OLED-Anzeige
// ======================================================================
// UTF-8 (z. B. "ä") in den Zeichensatz des Displays umwandeln
String fuerDisplay(const String& s) {
  String o;
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = (uint8_t)s[i];
    if (c < 0x80) { o += (char)c; continue; }
    if (c == 0xC3 && i + 1 < s.length()) {
      uint8_t d = (uint8_t)s[++i];
      switch (d) {
        case 0xA4: o += (char)0x84; break;  // ä
        case 0xB6: o += (char)0x94; break;  // ö
        case 0xBC: o += (char)0x81; break;  // ü
        case 0x84: o += (char)0x8E; break;  // Ä
        case 0x96: o += (char)0x99; break;  // Ö
        case 0x9C: o += (char)0x9A; break;  // Ü
        case 0x9F: o += (char)0xE1; break;  // ß
        case 0xA9: o += (char)0x82; break;  // é
        case 0xA1: o += (char)0xA0; break;  // á
        case 0xB1: o += (char)0xA4; break;  // ñ
        default:   o += '?';
      }
      continue;
    }
    // andere Sonderzeichen ueberspringen
    int laenge = (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : 2;
    i += laenge - 1;
    o += '?';
  }
  return o;
}

String zeitText(long ms) {
  if (ms < 0) ms = 0;
  long s = ms / 1000;
  char buf[8];
  snprintf(buf, sizeof(buf), "%ld:%02ld", s / 60, s % 60);
  return String(buf);
}

void lauftext(const String& t, int y) {
  int breite = t.length() * 6;
  if (breite <= 64) {
    display.setCursor(0, y);
    display.print(t);
    return;
  }
  int gesamt = breite + 18;           // Abstand zwischen den Wiederholungen
  int x = -(scrollPos % gesamt);
  display.setCursor(x, y);
  display.print(t);
  display.setCursor(x + gesamt, y);
  display.print(t);
}

void zeigeText(const String& z1, const String& z2, const String& z3, const String& z4) {
  if (!displayOk) return;
  display.clearDisplay();
  display.setTextSize(1);
  display.setCursor(0, 0);  display.print(z1);
  display.setCursor(0, 12); display.print(z2);
  display.setCursor(0, 24); display.print(z3);
  display.setCursor(0, 36); display.print(z4);
  display.display();
}

void zeigeIP() {
  String ip = WiFi.localIP().toString();
  int teil = ip.indexOf('.', ip.indexOf('.') + 1);   // nach dem 2. Punkt umbrechen
  zeigeText("WLAN ok!", "IP:", ip.substring(0, teil + 1), ip.substring(teil + 1));
}

void displayAktualisieren() {
  if (!displayOk) return;
  if (millis() - letzterFrame < 60) return;
  letzterFrame = millis();

  if (millis() < ipAnzeigenBis) return;   // IP wird gerade angezeigt

  display.clearDisplay();
  display.setTextSize(1);

  if (clientId.isEmpty() || refreshToken.isEmpty()) {
    String ip = WiFi.localIP().toString();
    int teil = ip.indexOf('.', ip.indexOf('.') + 1);
    display.setCursor(0, 0);  display.print("Setup im");
    display.setCursor(0, 10); display.print("Browser:");
    display.setCursor(0, 24); display.print(ip.substring(0, teil + 1));
    display.setCursor(0, 34); display.print(ip.substring(teil + 1));
  } else if (anzStatus == 2) {
    scrollPos++;
    lauftext(anzTitel, 0);
    lauftext(anzKuenstler, 11);

    long pos = anzFortschritt + (istAmSpielen ? (long)(millis() - anzStand) : 0);
    if (anzDauer > 0 && pos > anzDauer) pos = anzDauer;

    // Fortschrittsbalken
    display.drawRect(0, 23, 64, 5, SSD1306_WHITE);
    if (anzDauer > 0) {
      int fuell = (int)((pos * 62L) / anzDauer);
      display.fillRect(1, 24, fuell, 3, SSD1306_WHITE);
    }

    // Play-/Pause-Symbol
    if (istAmSpielen) {
      display.fillTriangle(0, 32, 0, 40, 5, 36, SSD1306_WHITE);
    } else {
      display.fillRect(0, 32, 2, 9, SSD1306_WHITE);
      display.fillRect(4, 32, 2, 9, SSD1306_WHITE);
    }

    // Zeiten
    display.setCursor(9, 33);
    display.print(zeitText(pos));
    String dauer = zeitText(anzDauer);
    display.setCursor(64 - dauer.length() * 6, 33);
    display.print(dauer);
  } else if (anzStatus == 1) {
    display.setCursor(0, 0);  display.print("Spotify");
    display.setCursor(0, 14); display.print("Nichts");
    display.setCursor(0, 24); display.print("l\x84uft");
    display.setCursor(0, 40); display.print("by Timo");
  } else if (anzStatus == 3) {
    display.setCursor(0, 0);  display.print("Spotify");
    display.setCursor(0, 14); display.print("Fehler -");
    display.setCursor(0, 24); display.print("siehe");
    display.setCursor(0, 34); display.print("Browser");
  } else {
    display.setCursor(0, 0);  display.print("Timo's");
    display.setCursor(0, 10); display.print("Spotify");
    display.setCursor(0, 20); display.print("Remote");
    display.setCursor(0, 36); display.print("lade ...");
  }
  display.display();
}

// ======================================================================
//  BOOT-Taste
// ======================================================================
void pruefeWlanReset(WiFiManager& wm) {
  pinMode(TASTER_PIN, INPUT_PULLUP);
  if (digitalRead(TASTER_PIN) == LOW) {
    Serial.println("BOOT gedrueckt – 3 s halten fuer WLAN-Reset ...");
    unsigned long start = millis();
    while (digitalRead(TASTER_PIN) == LOW) {
      if (millis() - start > 3000) {
        wm.resetSettings();
        Serial.println("WLAN-Daten geloescht. Neustart ...");
        delay(500);
        ESP.restart();
      }
      delay(10);
    }
  }
}

void pruefeTaste() {
  static int letzterZustand = HIGH;
  static unsigned long letzteAenderung = 0;
  int zustand = digitalRead(TASTER_PIN);
  if (zustand != letzterZustand && millis() - letzteAenderung > 50) {
    letzteAenderung = millis();
    letzterZustand = zustand;
    if (zustand == LOW && refreshToken.length()) {
      Serial.println("Taste: Play/Pause");
      int code = befehlSenden("toggle", 0);
      if (code >= 200 && code < 300) spielzustandWechseln();
      nowZeit = 0;
    }
  }
}

// ======================================================================
//  Setup / Loop
// ======================================================================
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\nTimo's Spotify-Remote startet ...");

  // OLED starten
  Wire.begin(OLED_SDA, OLED_SCL);
  displayOk = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (displayOk) { 
    display.ssd1306_command(SSD1306_SETCOMPINS);
    display.ssd1306_command(0x12);
    display.cp437(true);
    display.setTextWrap(false);
    display.setTextColor(SSD1306_WHITE);
    zeigeText("Timo's", "Spotify", "Remote", "startet...");
  } else {
    Serial.println("OLED nicht gefunden – laeuft ohne Display weiter");
  }

  prefs.begin("spotify", false);
  clientId     = prefs.getString("id", "");
  clientSecret = prefs.getString("secret", "");
  refreshToken = prefs.getString("refresh", "");

  WiFi.mode(WIFI_STA);
  WiFiManager wm;
  pruefeWlanReset(wm);

  wm.setTitle("Timo's Spotify-Remote");
  wm.setConfigPortalTimeout(180);
  wm.setAPCallback([](WiFiManager*) {
    zeigeText("WLAN-", "Setup:", "Timo-", "Spotify");
  });
  zeigeText("Verbinde", "mit", "WLAN ...", "");
  if (!wm.autoConnect(AP_NAME)) {
    Serial.println("Keine WLAN-Verbindung – Neustart");
    delay(1000);
    ESP.restart();
  }

  Serial.print("Verbunden! Oeffne im Browser: http://");
  Serial.println(WiFi.localIP());
  zeigeIP();
  ipAnzeigenBis = millis() + 5000;   // IP 5 Sekunden lang anzeigen

  server.on("/", handleRoot);
  server.on("/setup", HTTP_POST, handleSetup);
  server.on("/code", HTTP_POST, handleCode);
  server.on("/reset", handleReset);
  server.on("/api/now", handleNow);
  server.on("/api/cmd", handleCmd);
  server.begin();
}

void loop() {
  server.handleClient();
  pruefeTaste();

  // Spotify regelmaessig abfragen, damit das Display auch ohne offene Webseite aktuell ist
  if (refreshToken.length() && millis() - nowZeit > 4000) {
    nowAktualisieren();
  }

  displayAktualisieren();

  if (WiFi.status() != WL_CONNECTED) {
    static unsigned long letzterVersuch = 0;
    if (millis() - letzterVersuch > 30000) {
      letzterVersuch = millis();
      WiFi.reconnect();
    }
  }
}
