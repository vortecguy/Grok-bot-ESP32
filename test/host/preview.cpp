// Renders every screen with the firmware's own drawing code (src/Ui.cpp) into images: make -C test/host preview
#include <Adafruit_GFX.h>
#include <U8g2_for_Adafruit_GFX.h>

#include <cstdio>
#include <string>

#include "Ui.h"

static void render(const std::string& name, const ui::View& v, uint32_t ms = 1234) {
    GFXcanvas16 c(480, 320);
    U8G2_FOR_ADAFRUIT_GFX u8;
    u8.begin(c);
    ui::draw(c, u8, v, ms);
    const std::string path = "build/" + name + ".ppm";
    FILE* f = fopen(path.c_str(), "wb");
    fprintf(f, "P6\n480 320\n255\n");
    for (int i = 0; i < 480 * 320; i++) {
        const uint16_t px = c.getBuffer()[i];
        const uint8_t rgb[3] = {(uint8_t)(((px >> 11) & 0x1F) * 255 / 31), (uint8_t)(((px >> 5) & 0x3F) * 255 / 63),
                                (uint8_t)((px & 0x1F) * 255 / 31)};
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
    printf("wrote %s\n", path.c_str());
}

static ui::View mainView(ui::Agent a, ui::Mic m, const char* status) {
    ui::View v;
    v.screen = ui::Screen::Main;
    v.agent = a;
    v.mic = m;
    v.name = "Grok";
    v.status = status;
    v.clock = "9:41 AM";
    return v;
}

int main() {
    ui::View v;
    v.title = "Connecting to WiFi";
    v.line1 = "Hold the screen 6 seconds for WiFi setup";
    render("01_connecting", v);

    v = ui::View();
    v.screen = ui::Screen::Hotspot;
    v.qr = "WIFI:T:WPA;S:GrokBot-a1b2c3;P:k7mq2xw9hp;;";
    v.title = "Set up WiFi";
    v.line1 = "Scan to join the setup hotspot GrokBot-a1b2c3.";
    v.line2 = "Password: k7mq2xw9hp";
    v.line3 = "Then choose your WiFi on the page that opens (or browse to 10.42.0.1).";
    render("02_hotspot", v);

    v = ui::View();
    v.screen = ui::Screen::SignIn;
    v.qr = "http://192.168.1.57/param";
    v.title = "Sign in to Grok";
    v.line1 = "Scan with your phone, or open http://192.168.1.57/param";
    v.line2 = "Paste an xAI API key from console.x.ai.";
    v.line3 = "The key stays on this device.";
    render("03_sign_in", v);

    render("10_idle", mainView(ui::Agent::Idle, ui::Mic::Idle, "Say \"Hey Grok\" or tap me"));
    render("11_muted", mainView(ui::Agent::Idle, ui::Mic::Muted, "Microphone off"));
    ui::View l = mainView(ui::Agent::Listening, ui::Mic::Live, "Listening...");
    l.micLevel = 0.6f;
    render("12_listening", l);
    render("13_thinking", mainView(ui::Agent::Thinking, ui::Mic::Live, "Thinking..."));
    ui::View s = mainView(ui::Agent::Speaking, ui::Mic::Live, "");
    s.outLevel = 0.8f;
    static String cap = ui::printable(
        "Sure \xe2\x80\x94 the Falcon 9 first stage lands about eight minutes after launch. Today\xe2\x80\x99s weather "
        "at the Cape looks good, with a 90% chance of favorable conditions \xf0\x9f\x9a\x80.");
    s.caption = cap.c_str();
    for (int i = 0; i < 6; i++) render("14_speaking_" + std::to_string(i), s, 1000 + i * 33);
    render("15_error", mainView(ui::Agent::Error, ui::Mic::Idle, "Couldn't reach Grok. Check the API key"));
    {
        ui::View v = mainView(ui::Agent::Idle, ui::Mic::Idle, "Pasta is done  -  tap to stop");
        v.timers = "Pasta 0:00\nEggs 4:32\nRoast chicken 1:02:10";
        v.alert = true;
        render("16_timers", v);
    }
    return 0;
}
