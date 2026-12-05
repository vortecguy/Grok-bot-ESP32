// The user's calendar, read from its secret iCal address (Google Calendar: Settings > the calendar > "Secret
// address in iCal format"). Fetched every 10 minutes in its own task; the events of the next 8 days are kept.
#pragma once

#include <Arduino.h>

#include <vector>

#include "Ics.h"

namespace calendar {

void begin();
void setUrl(const String& url);   // from the settings; fetches soon
bool configured();
std::vector<ics::Event> events();  // from a day ago to 8 days ahead, by start time
String status();                   // for the log and the settings page: what the last fetch did

}  // namespace calendar
