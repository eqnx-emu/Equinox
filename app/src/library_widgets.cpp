//
//  library_widgets.cpp
//  Equinox
//

#include "library_widgets.hpp"

#include <borealis.hpp>

#if defined(EQX_EMU_UI)

using namespace brls::literals;

std::string libraryStopText(emu::DataStop stop) {
    switch (stop) {
    case emu::DataStop::Offline:
        return "library/stop/offline"_i18n;
    case emu::DataStop::BadLogin:
        return "library/stop/bad_login"_i18n;
    case emu::DataStop::Quota:
        return "library/stop/quota"_i18n;
    case emu::DataStop::Disk:
        return "library/stop/disk"_i18n;
    case emu::DataStop::None:
    case emu::DataStop::Cancelled:
        break;
    }
    return "";
}

#endif // EQX_EMU_UI
