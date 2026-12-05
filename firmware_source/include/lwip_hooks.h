#pragma once
// lwIP includes this (ESP_IDF_LWIP_HOOK_FILENAME, set in src/CMakeLists.txt) at the top of
// lwip_default_hooks.h, which declares lwip_dhcp_on_extra_option before declaring the
// structs it takes, so they would be types of that declaration alone and not match the
// call or the definition. Declare them first.
struct dhcp;
struct pbuf;
