// std.json.Value の表現。パーサーやシリアライザーを使わない生成コードからも参照できる。
#pragma once

#include <memory>

namespace kirx::rt {

struct JsonNode;

struct Json {
    // 空のポインタは JSON の null。コピーは変更不可のノードを共有する。
    std::shared_ptr<const JsonNode> node;
};

} // namespace kirx::rt
