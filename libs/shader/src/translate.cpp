// Frontend dispatch by source format.
#include <shader/translate.hpp>

namespace shader {

std::expected<Spirv, Error> translate_dxil(std::span<const std::byte> blob, const Options& options);

std::expected<Spirv, Error> translate(std::span<const std::byte> blob, const Options& options) {
    const ContainerInfo info = inspect(blob);
    switch (info.format) {
    case SourceFormat::dxil:
        return translate_dxil(blob, options);
    case SourceFormat::dxbc:
        // dxbc-spirv is fetched with dxil-spirv; no title has needed it yet.
        return std::unexpected(Error{"DXBC (SM 4/5) shaders: no frontend wired yet"});
    case SourceFormat::unknown:
        break;
    }
    return std::unexpected(Error{"unknown shader format (not a DXBC container with DXIL)"});
}

} // namespace shader
