#pragma once

#include "vm/value.h"

#include <string>

namespace gay {

// The way print shows a value. Strings have no quotes.
void appendDisplay(std::string& out, Value value);
// The way a value is shown inside a table or an error message. Strings have quotes.
std::string inspect(Value value);
// The same, cut off after a few words, for error messages
std::string summarize(Value value);

}
