// The crew a sale is shared by, as dirttown.exe counts it (RE ledger Q14).
//
// A sale pays sale × [pay] crew[min(n, len) - 1] / n into the account, where n, "crew of n" on the
// truck card, is the size of the game's player list. That list holds the host, so on a dtserver
// the server's own seat counts as a crew member: one player sees "crew of 2" and is paid as two.
//
// The seller's game counts n in its sell function and sends it with the sale; the host pays on
// the n in the message. dtclient takes the server's seat off the seller's count; dtserver counts
// again for every player's sale, so a player on an older client is paid right too.
#pragma once
#include <cstdint>
#include <optional>
#include <string>

namespace dt::crew {

// The sell function's crew count, in build 27184849 at 0x140ec03c8:
//   mov rcx,[G+begin]; mov r12,rdx; mov edi,r9d; mov rax,[G+end]; mov [rsp+..],r8
//   mov r8,0xcccccccccccccccd; mov edx,1; vmovsd xmm0,[r12+..]
//   sub rax,rcx; sar rax,3; imul rax,r8              ; (end - begin) / 40
//   cmp [G+end],rcx; lea r8,[G+pay]; cmovne edx,eax   ; 1 when the list is empty
//   mov [r12+crew],edx; call <pay>
struct SellSite {
    std::uint8_t* cmov = nullptr;  // `cmovne edx,eax; mov [r12+crew],edx`, 8 bytes
    std::int32_t listBegin = 0;    // G offsets of the player list (40-byte entries)
    std::int32_t listEnd = 0;
    std::uint8_t saleCrew = 0;     // the sale record's crew field
};

// Null, with the reason in `why`, when the signature does not match exactly once.
std::optional<SellSite> FindSellSite(std::string* why);

}  // namespace dt::crew
