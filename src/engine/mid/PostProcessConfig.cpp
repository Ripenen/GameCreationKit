#include "mid/PostProcessConfig.hpp"

#include "core/ConfigCodec.hpp"

namespace gck {

void ApplyPostProcessConfig(const ConfigAsset& config, PostProcessSettings& outSettings) noexcept {
    if (!config.IsLoaded()) {
        return;
    }

    // Tone mapping & exposure
    if (config.HasKey("toneMapping")) {
        const std::string_view mode = config.GetString("toneMapping");
        if (ConfigKeysEqualCI(mode, "Neutral")) {
            outSettings.toneMapping = ToneMappingMode::Neutral;
        } else if (ConfigKeysEqualCI(mode, "AcesFilmic") || ConfigKeysEqualCI(mode, "ACES")) {
            outSettings.toneMapping = ToneMappingMode::AcesFilmic;
        }
    }
    if (config.HasKey("aaMode")) {
        const std::string_view aa = config.GetString("aaMode");
        if (ConfigKeysEqualCI(aa, "Off")) {
            outSettings.aaMode = PostAaMode::Off;
        } else if (ConfigKeysEqualCI(aa, "Fxaa")) {
            outSettings.aaMode = PostAaMode::Fxaa;
        } else if (ConfigKeysEqualCI(aa, "FxaaHigh")) {
            outSettings.aaMode = PostAaMode::FxaaHigh;
        } else if (ConfigKeysEqualCI(aa, "Smaa")) {
            outSettings.aaMode = PostAaMode::Smaa;
        }
    }

    outSettings.exposure = config.GetFloat("exposure", outSettings.exposure);
    outSettings.postExposure = config.GetFloat("postExposure", outSettings.postExposure);
    outSettings.postExposure = config.GetFloat("colorAdjustments.postExposure", outSettings.postExposure);

    // Bloom
    outSettings.bloomThreshold = config.GetFloat("bloom.threshold", outSettings.bloomThreshold);
    outSettings.bloomSoftKnee = config.GetFloat("bloom.softKnee", outSettings.bloomSoftKnee);
    outSettings.bloomIntensity = config.GetFloat("bloom.intensity", outSettings.bloomIntensity);

    // Vignette
    outSettings.vignetteIntensity = config.GetFloat("vignette.intensity", outSettings.vignetteIntensity);

    // Color adjustments
    outSettings.gamma = config.GetFloat("colorAdjustments.gamma",
        config.GetFloat("gamma", outSettings.gamma));
    outSettings.contrast = config.GetFloat("colorAdjustments.contrast",
        config.GetFloat("contrast", outSettings.contrast));
    outSettings.saturation = config.GetFloat("colorAdjustments.saturation",
        config.GetFloat("saturation", outSettings.saturation));

    // White balance
    outSettings.temperature = config.GetFloat("whiteBalance.temperature",
        config.GetFloat("temperature", outSettings.temperature));
    outSettings.tint = config.GetFloat("whiteBalance.tint",
        config.GetFloat("tint", outSettings.tint));

    // Split toning
    outSettings.splitShadows = config.GetColor3f("splitToning.shadows", outSettings.splitShadows);
    outSettings.splitHighlights = config.GetColor3f("splitToning.highlights", outSettings.splitHighlights);
    outSettings.splitBalance = config.GetFloat("splitToning.balance", outSettings.splitBalance);
    outSettings.splitStrength = config.GetFloat("splitToning.strength", outSettings.splitStrength);

    // Lens & film effects
    outSettings.chromaticAberration = config.GetFloat("chromaticAberration",
        config.GetFloat("lens.chromaticAberration", outSettings.chromaticAberration));
    outSettings.filmGrainIntensity = config.GetFloat("filmGrain.intensity", outSettings.filmGrainIntensity);
    outSettings.filmGrainResponse = config.GetFloat("filmGrain.response", outSettings.filmGrainResponse);
}

bool LoadPostProcessConfig(
    std::string_view logicalPath, PostProcessSettings& outSettings, std::string* outError) {
    ConfigAsset asset;
    if (!asset.Load(logicalPath, outError)) {
        return false;
    }
    ApplyPostProcessConfig(asset, outSettings);
    return true;
}

} // namespace gck
