#pragma once
namespace automation {
inline bool insufficientSupply(long long sent,double planned) {
    return sent < .995*planned;
}
}
