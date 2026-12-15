#pragma once

#include <string>
#include <vector>

namespace fastchess {

class UCIOption {
   public:
    enum class Type { Button, Check, Combo, Spin, String };

    virtual ~UCIOption()                                 = default;
    virtual std::string getName() const                  = 0;
    virtual void setValue(const std::string& value)      = 0;
    virtual std::string getValue() const                 = 0;
    virtual bool isValid(const std::string& value) const = 0;
    virtual Type getType() const                         = 0;

    // Optional metadata for GUI config dialogs; empty/zero when not applicable.
    virtual std::string getMin() const { return ""; }
    virtual std::string getMax() const { return ""; }
    virtual std::vector<std::string> getChoices() const { return {}; }
};

}  // namespace fastchess
