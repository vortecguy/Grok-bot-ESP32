// Speed over size for the per-pixel drawing (the build default is -Os).
#pragma GCC optimize("O2", "fast-math")

#include "Ui.h"

#include <math.h>
#include <qrcodegen.h>

namespace ui {
namespace {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

// ---- Look ---------------------------------------------------------------------------------------------------
// The agent is the Chief of Staff character: an orange rounded hexagon, tilted, with two dark pill-shaped eyes.
// Colours, sizes and motion live here and in drawAgent().
constexpr uint16_t BG = rgb(0, 0, 0);
constexpr uint16_t TEXT = rgb(235, 235, 235);
constexpr uint16_t DIM = rgb(130, 130, 130);
constexpr uint16_t MIC_GRAY = rgb(110, 110, 110);
constexpr uint16_t MIC_GREEN = rgb(48, 209, 88);
constexpr uint16_t MIC_RED = rgb(235, 64, 52);
struct Rgb { float r, g, b; };
constexpr Rgb BODY = {238, 114, 58};
constexpr Rgb BODY_ERROR = {140, 84, 72};
constexpr Rgb EYE = {22, 22, 22};
constexpr float BODY_IDLE_R = 50, BODY_ACTIVE_R = 58;  // the hexagon's inner radius, in pixels
constexpr float TILT = -0.30f;                          // radians; negative leans the top to the left
constexpr float CORNER = 0.30f;                         // corner rounding, as a share of the radius
// --------------------------------------------------------------------------------------------------------------

inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

// sqrt from the inverse-square-root estimate and two Newton steps: multiplications only (the ESP32-S3's
// sqrtf is a slow software routine), accurate to well under a pixel at these sizes.
inline float fastSqrt(float x) {
    if (x <= 0) return 0;
    union { float f; uint32_t i; } u = {x};
    u.i = 0x5f3759df - (u.i >> 1);
    float r = u.f;
    r *= 1.5f - 0.5f * x * r * r;
    r *= 1.5f - 0.5f * x * r * r;
    return x * r;
}

// Signed distance to a hexagon with inner radius r, flat top and bottom (Inigo Quilez's formulation).
inline float sdHexagon(float px, float py, float r) {
    constexpr float kx = -0.866025404f, ky = 0.5f, kz = 0.577350269f;
    px = fabsf(px);
    py = fabsf(py);
    const float d = fminf(kx * px + ky * py, 0.f);
    px -= 2 * d * kx;
    py -= 2 * d * ky;
    px -= fminf(fmaxf(px, -kz * r), kz * r);
    py -= r;
    const float l = px == 0 ? fabsf(py) : fastSqrt(px * px + py * py);
    return py < 0 ? -l : l;
}

// Distance to a vertical segment (x, y0..y1), for the pill eyes.
inline float sdVSeg(float px, float py, float x, float y0, float y1) {
    const float dy = py < y0 ? py - y0 : py > y1 ? py - y1 : 0;
    const float dx = px - x;
    return dy == 0 ? fabsf(dx) : fastSqrt(dx * dx + dy * dy);
}

struct Pose {
    float cx, cy;         // centre on screen
    float r;              // hexagon inner radius
    float tilt;           // radians
    float sx = 1, sy = 1; // squash and stretch
    float lookX = 0, lookY = 0;  // eye offset, in units of r
    float eyeLen = 0.15f;        // eye half-length, in units of r
    float eyeR = 0.11f;          // eye half-width, in units of r
    float glow = 0;              // 0..1, a soft halo
    Rgb body = BODY;
};

// Draws the character pixel by pixel (antialiased). Only pixels near the outline or an eye need the distance
// maths: the rest are plainly inside (body colour) or outside (skipped).
void drawCharacter(GFXcanvas16& g, const Pose& p) {
    uint16_t* buf = g.getBuffer();
    const int W = g.width(), H = g.height();
    const float smax = fmaxf(p.sx, p.sy), smin = fminf(p.sx, p.sy);
    const float glowW = p.glow > 0 ? 16.f : 0.f;
    const float inner = p.r * (1 - CORNER), round = p.r * CORNER;
    const float rOut = (inner * 1.1547f + round) * smax + glowW + 1.5f;  // nothing to draw beyond this
    const float rIn = p.r * smin - 1.5f;                                // solid body within this
    const float rOut2 = rOut * rOut, rIn2 = rIn > 0 ? rIn * rIn : 0;
    const float c = cosf(p.tilt), s = sinf(p.tilt);
    const float isx = 1 / p.sx, isy = 1 / p.sy, iglow = glowW > 0 ? 1 / glowW : 0;
    // Eyes, in the body's own coordinates: side by side, a little above the middle.
    const float lx = p.lookX * p.r, ly = p.lookY * p.r;
    const float exL = -0.27f * p.r + lx, exR = 0.27f * p.r + lx, eyc = -0.04f * p.r + ly;
    const float len = p.eyeLen * p.r, er = p.eyeR * p.r;
    const float eyeBoxY = len + er + 1, eyeBoxX = er + 1;
    const uint16_t solid = rgb((uint8_t)p.body.r, (uint8_t)p.body.g, (uint8_t)p.body.b);

    const int y0 = max(0, (int)(p.cy - rOut)), y1 = min(H - 1, (int)(p.cy + rOut) + 1);
    for (int y = y0; y <= y1; y++) {
        const float dy = y - p.cy;
        const float span2 = rOut2 - dy * dy;
        if (span2 <= 0) continue;
        const float span = fastSqrt(span2);
        const int x0 = max(0, (int)(p.cx - span)), x1 = min(W - 1, (int)(p.cx + span) + 1);
        uint16_t* row = buf + y * W;
        for (int x = x0; x <= x1; x++) {
            const float dx = x - p.cx;
            const float bx = (c * dx + s * dy) * isx;  // screen -> body coordinates (undo the tilt and squash)
            const float by = (-s * dx + c * dy) * isy;
            const bool solidBody = dx * dx + dy * dy < rIn2;
            const float d = solidBody ? -2.f : (sdHexagon(bx, by, inner) - round) * smin;
            if (d > glowW) continue;
            const float a = clamp01(0.5f - d);
            float e = 0;
            if (a > 0 && fabsf(by - eyc) < eyeBoxY) {
                if (fabsf(bx - exL) < eyeBoxX) e = clamp01(0.5f - (sdVSeg(bx, by, exL, eyc - len, eyc + len) - er));
                else if (fabsf(bx - exR) < eyeBoxX) e = clamp01(0.5f - (sdVSeg(bx, by, exR, eyc - len, eyc + len) - er));
            }
            if (a >= 1 && e <= 0) {
                row[x] = solid;
                continue;
            }
            float r = p.body.r, gg = p.body.g, b = p.body.b;
            if (e > 0) {
                r += (EYE.r - r) * e;
                gg += (EYE.g - gg) * e;
                b += (EYE.b - b) * e;
            }
            if (a < 1) {  // the edge and the halo: blend the body over the glow
                const float k = glowW > 0 ? 1 - fmaxf(d, 0.f) * iglow : 0;
                const float h = p.glow * 0.45f * k * k * (1 - a);
                r = r * a + p.body.r * h;
                gg = gg * a + p.body.g * h;
                b = b * a + p.body.b * h;
            }
            row[x] = rgb((uint8_t)r, (uint8_t)gg, (uint8_t)b);
        }
    }
}

// 1 with the eyes open, toward 0 during a blink: one every ~4 s, now and then a double.
float blink(float t) {
    const float period = 4.3f, len = 0.16f;
    const float ph = fmodf(t, period);
    const int cycle = (int)(t / period);
    float k = 1;
    if (ph < len) k = fabsf(ph - len / 2) / (len / 2);
    else if (cycle % 3 == 1 && ph > 0.3f && ph < 0.3f + len) k = fabsf(ph - 0.3f - len / 2) / (len / 2);
    return fmaxf(0.1f, k);
}

void drawAgent(GFXcanvas16& g, const View& v, uint32_t now) {
    const float t = now / 1000.0f;
    Pose p;
    p.cx = AGENT_CX;
    p.cy = AGENT_CY;
    p.r = BODY_ACTIVE_R;
    p.tilt = TILT;
    switch (v.agent) {
        case Agent::Idle: {  // floating gently, glancing around, blinking
            p.r = BODY_IDLE_R;
            p.cy += 4 * sinf(t * 1.3f);
            p.tilt += 0.05f * sinf(t * 0.7f);
            p.lookX = 0.06f * sinf(t * 0.37f) * (sinf(t * 0.11f) > 0 ? 1 : 0);
            p.eyeLen *= blink(t);
            break;
        }
        case Agent::Connecting: {  // a quick wiggle, eyes scanning
            p.tilt += 0.25f * sinf(t * 4);
            p.lookX = 0.08f * sinf(t * 3);
            p.glow = 0.3f;
            break;
        }
        case Agent::Listening: {  // leaning in: bigger, eyes wide, the halo following the voice it hears
            const float lvl = v.micLevel;
            p.r *= 1 + 0.07f * lvl;
            p.cy += 2 * sinf(t * 2);
            p.eyeLen *= 1.15f * blink(t + 1.7f);
            p.lookY = -0.03f;
            p.glow = 0.35f + 0.65f * lvl;
            break;
        }
        case Agent::Thinking: {  // eyes up and circling, a slow rock, dots orbiting
            p.tilt += 0.12f * sinf(t * 1.6f);
            p.lookX = 0.1f * cosf(t * 2.2f);
            p.lookY = -0.08f + 0.03f * sinf(t * 2.2f);
            p.glow = 0.25f + 0.1f * sinf(t * 3);
            break;
        }
        case Agent::Speaking: {  // squash and stretch with the voice, eyes smiling into it
            const float lvl = v.outLevel;
            p.sx = 1 + 0.06f * lvl;
            p.sy = 1 - 0.05f * lvl + 0.04f * lvl * sinf(t * 11);
            p.cy -= 4 * lvl;
            p.tilt += 0.04f * sinf(t * 2.3f);
            p.eyeLen *= (1 - 0.35f * lvl) * blink(t + 0.9f);
            p.glow = 0.3f + 0.6f * lvl;
            break;
        }
        case Agent::Error: {  // dull colour, slumped, eyes reduced to dots
            p.r = BODY_IDLE_R;
            p.tilt += 0.2f;
            p.cy += 6;
            p.body = BODY_ERROR;
            p.eyeLen = 0.02f;
            p.lookY = 0.08f;
            break;
        }
    }
    drawCharacter(g, p);
    if (v.agent == Agent::Thinking) {
        for (int i = 0; i < 3; i++) {
            const float a = t * 3.0f - i * 0.5f;
            const float rr = p.r * 1.55f;
            const float k = 1 - i * 0.3f;
            g.fillCircle(p.cx + cosf(a) * rr, p.cy + sinf(a) * rr, 6 - i * 1.5f,
                         rgb(BODY.r * k, BODY.g * k, BODY.b * k));
        }
    }
}

void drawMic(GFXcanvas16& g, Mic m) {
    const uint16_t c = m == Mic::Muted ? MIC_RED : m == Mic::Live ? MIC_GREEN : MIC_GRAY;
    const int x = 22, y = 14;  // icon box about 46 x 58
    g.fillRoundRect(x + 13, y, 20, 34, 10, c);  // capsule
    for (int k = 0; k < 3; k++) {               // cradle: a U around the capsule
        const int r = 18 - k;
        g.drawCircleHelper(x + 23, y + 20, r, 4 | 8, c);
        g.drawFastVLine(x + 23 - r, y + 12, 8, c);
        g.drawFastVLine(x + 23 + r, y + 12, 8, c);
    }
    g.fillRect(x + 21, y + 38, 4, 10, c);   // stem
    g.fillRoundRect(x + 11, y + 46, 24, 4, 2, c);  // base
    if (m == Mic::Muted) {  // slash, with a dark edge so it reads over the icon
        for (int k = -5; k <= 5; k++) {
            const uint16_t col = (k < -2 || k > 2) ? BG : c;
            g.drawLine(x + 2 + k, y - 2, x + 44 + k, y + 54, col);
        }
    }
}

constexpr int NAME_Y = 248;

void centered(U8G2_FOR_ADAFRUIT_GFX& u8, const char* s, int y, int cx = 240) {
    const int w = u8.getUTF8Width(s);
    u8.setCursor(cx - w / 2, y);
    u8.print(s);
}

// Word-wraps s to width and draws its last `lines` lines centered, ending at baseline yLast.
// Measuring text is slow with these fonts, so the wrap is redone only when the text changes.
void captionLines(U8G2_FOR_ADAFRUIT_GFX& u8, const char* s, int width, int lines, int yLast, int lineH) {
    static String lastText, out[3];
    static int count = 0;
    if (strcmp(lastText.c_str(), s) == 0) {
        const int first = count > lines ? count - lines : 0;
        for (int i = first; i < count; i++) centered(u8, out[i].c_str(), yLast - (count - 1 - i) * lineH);
        return;
    }
    lastText = s;
    count = 0;
    String line, word;
    auto flushLine = [&]() {
        if (count == 3) {
            out[0] = out[1];
            out[1] = out[2];
            count = 2;
        }
        out[count++] = line;
        line = "";
    };
    auto addWord = [&]() {
        if (!word.length()) return;
        String tryLine = line.length() ? line + " " + word : word;
        if (u8.getUTF8Width(tryLine.c_str()) > width && line.length()) {
            flushLine();
            line = word;
        } else {
            line = tryLine;
        }
        word = "";
    };
    for (const char* p = s; *p; p++) {
        if (*p == ' ' || *p == '\n') addWord();
        else word += *p;
    }
    addWord();
    if (line.length()) flushLine();
    const int first = count > lines ? count - lines : 0;
    for (int i = first; i < count; i++) centered(u8, out[i].c_str(), yLast - (count - 1 - i) * lineH);
}

void drawQr(GFXcanvas16& g, const char* text, int x, int y, int maxSize) {
    static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(10)];
    static uint8_t tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(10)];
    if (!qrcodegen_encodeText(text, tmp, qr, qrcodegen_Ecc_MEDIUM, 1, 10, qrcodegen_Mask_AUTO, true)) return;
    const int n = qrcodegen_getSize(qr);
    const int scale = maxSize / (n + 4);
    const int size = (n + 4) * scale;
    g.fillRect(x, y, size, size, rgb(255, 255, 255));  // with a 2-module quiet zone
    for (int r = 0; r < n; r++)
        for (int c = 0; c < n; c++)
            if (qrcodegen_getModule(qr, c, r)) g.fillRect(x + (c + 2) * scale, y + (r + 2) * scale, scale, scale, BG);
}

uint32_t fnv(uint32_t h, const char* s) {
    for (; s && *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

}  // namespace

bool inMic(int16_t x, int16_t y) { return x >= MIC_X && x < MIC_X + MIC_W && y >= MIC_Y && y < MIC_Y + MIC_H; }

bool inAgent(int16_t x, int16_t y) {
    const int dx = x - AGENT_CX, dy = y - AGENT_CY;
    return dx * dx + dy * dy <= AGENT_TOUCH_R * AGENT_TOUCH_R;
}

uint32_t staticHash(const View& v) {
    uint32_t h = 2166136261u;
    h = (h ^ (uint8_t)v.screen) * 16777619u;
    h = (h ^ (uint8_t)v.mic) * 16777619u;
    h = (h ^ (uint8_t)(v.agent == Agent::Idle)) * 16777619u;  // the name shows only while active
    h = (h ^ (uint8_t)v.alert) * 16777619u;
    for (const char* s : {v.name, v.status, v.caption, v.clock, v.qr, v.title, v.line1, v.line2, v.line3, v.timers})
        h = fnv(h, s);
    return h;
}

uint32_t agentUs = 0;

void draw(GFXcanvas16& g, U8G2_FOR_ADAFRUIT_GFX& u8, const View& v, uint32_t now) {
    g.fillScreen(BG);
    u8.setFontMode(1);
    u8.setBackgroundColor(BG);
    u8.setForegroundColor(TEXT);

    if (v.screen == Screen::Connecting) {
        View a = v;
        a.agent = Agent::Connecting;
        drawAgent(g, a, now);
        u8.setFont(u8g2_font_helvB18_tf);
        centered(u8, v.title, 286);
        u8.setFont(u8g2_font_helvR12_tf);
        u8.setForegroundColor(DIM);
        centered(u8, v.line1, 308);
        return;
    }
    if (v.screen == Screen::Hotspot || v.screen == Screen::SignIn) {
        drawQr(g, v.qr, 16, 40, 240);
        const int tx = 272;
        u8.setFont(u8g2_font_helvB18_tf);
        u8.setCursor(tx, 64);
        u8.print(v.title);
        u8.setFont(u8g2_font_helvR12_tf);
        int y = 104;
        for (const char* s : {v.line1, v.line2, v.line3}) {
            if (!*s) continue;
            // up to two wrapped lines per item in the right-hand column
            String rest = s, line;
            while (rest.length()) {
                int cut = rest.length();
                while (u8.getUTF8Width(rest.substring(0, cut).c_str()) > 480 - tx - 12) {
                    const int sp = rest.lastIndexOf(' ', cut - 1);
                    if (sp <= 0) break;
                    cut = sp;
                }
                u8.setCursor(tx, y);
                u8.print(rest.substring(0, cut).c_str());
                rest = rest.substring(cut);
                rest.trim();
                y += 20;
            }
            y += 10;
        }
        return;
    }

    // Main screen
#ifdef ESP_PLATFORM
    const uint32_t a0 = micros();
    drawAgent(g, v, now);
    agentUs = micros() - a0;
#else
    drawAgent(g, v, now);
#endif
    drawMic(g, v.mic);
    u8.setFont(u8g2_font_helvR14_tf);
    u8.setForegroundColor(DIM);
    u8.setCursor(470 - u8.getUTF8Width(v.clock), 30);
    u8.print(v.clock);
    if (*v.timers) {  // under the clock, right-aligned, in the agent's colour
        u8.setForegroundColor(rgb(BODY.r, BODY.g, BODY.b));
        const char* p = v.timers;
        int y = 58;
        for (int i = 0; i < 4 && *p; i++, y += 24) {
            const char* nl = strchr(p, '\n');
            String line = nl ? String(p).substring(0, nl - p) : String(p);
            if (u8.getUTF8Width(line.c_str()) > 112) {  // shorten the name, keep the time
                const int sp = line.lastIndexOf(' ', line.length() - 1);
                String name = line.substring(0, sp), time = line.substring(sp);
                while (name.length() > 1 && u8.getUTF8Width((name + ".." + time).c_str()) > 112)
                    name = name.substring(0, name.length() - 1);
                line = name + ".." + time;
            }
            u8.setCursor(470 - u8.getUTF8Width(line.c_str()), y);
            u8.print(line.c_str());
            p = nl ? nl + 1 : p + strlen(p);
        }
    }
    if (v.agent != Agent::Idle) {  // the name under the character, as in the app
        u8.setFont(u8g2_font_helvB18_tf);
        u8.setForegroundColor(TEXT);
        centered(u8, v.name, NAME_Y);
    }
    if (*v.caption) {
        u8.setFont(u8g2_font_helvR14_tf);
        u8.setForegroundColor(TEXT);
        captionLines(u8, v.caption, 440, 2, 312, 21);
    } else {
        u8.setFont(u8g2_font_helvR14_tf);
        u8.setForegroundColor(v.alert ? rgb(BODY.r, BODY.g, BODY.b) : v.agent == Agent::Error ? MIC_RED : DIM);
        centered(u8, v.status, 296);
    }
}

String printable(const String& in) {
    String out;
    out.reserve(in.length());
    const char* s = in.c_str();
    while (*s) {
        const uint8_t c = *s;
        uint32_t cp;
        int n;
        if (c < 0x80) { cp = c; n = 1; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; n = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; n = 3; }
        else { cp = c & 0x07; n = 4; }
        for (int i = 1; i < n; i++) {
            if (!s[i]) return out;
            cp = (cp << 6) | (s[i] & 0x3F);
        }
        s += n;
        switch (cp) {
            case 0x2018: case 0x2019: case 0x2032: out += '\''; continue;
            case 0x201C: case 0x201D: out += '"'; continue;
            case 0x2013: case 0x2014: out += '-'; continue;
            case 0x2026: out += "..."; continue;
            case 0x00A0: out += ' '; continue;
            default: break;
        }
        if (cp == '\r' || cp == '*' || cp == '#') continue;  // stray markdown
        // "favorable conditions 🚀." loses the emoji: drop the space it leaves before the punctuation too
        if ((cp == '.' || cp == ',' || cp == '!' || cp == '?') && out.length() && out.c_str()[out.length() - 1] == ' ')
            out.remove(out.length() - 1, 1);
        if (cp < 0x100) {
            if (cp < 0x80) out += (char)cp;
            else { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
        }
        // anything else (emoji, other scripts) is dropped: the fonts can't draw it
    }
    return out;
}

}  // namespace ui
