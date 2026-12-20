// In-game multiplayer chat overlay for dtclient.
// Passive feed (click-through, bottom-left) auto-hides after 12 s; pressing the chat key (T by
// default) opens an input box to send messages over the dtserver side channel.
#pragma once
#include <functional>
#include <string>

namespace dt::client {

struct ChatConfig {
    bool enabled = true;
    unsigned key = 'T';  // virtual-key code (default 'T')
    std::string keyName = "T";
};

void ChatStart(const ChatConfig& cfg, std::function<void(const std::string&)> onSend);
void ChatStop();
void ChatSetConnected(bool connected);
void ChatPush(const std::string& sender, const std::string& text, bool isServer = false);

}  // namespace dt::client
