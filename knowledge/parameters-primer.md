Floe must keep backwards compatibility with all old parameters. Floe might be saved in DAW projections and any automatable parameter might have automations assigned to it. Some DAWs save this automation using the parameters true value, some DAWs save it using a normalised (0 to 1) representation of the parameter.

Therefore, parameters must NEVER:
- be removed
- have their min/max/projection change
- have new values added to a menu/enum - this changes the max

Instead, when we want to change a parameter, we must:
- Mark the existing parameter as legacy (enum in param_descriptors.hpp; name, tooltip, flags in param_descriptors.cpp)
- Create a new parameter with our desired attributes
- Set its `added_in_generation` to one more than the highest shipped generation (needed to avoid breaking AUv2 automation), and add its id to the snapshot in `TestParamGenerationsMatchSnapshot`
- Consult what we need to change in legacy_param_logic.hpp/cpp file
- Add new version to StateVersion and handle the case to ensure old presets/DAW saves sound identical to before, explicitly handing 'if < version' in AdaptNewerParams

The only occasion where we can modify the existing parameter (and reuse a StateVersion) is when the parameter has never been shipped (`gh release view --json name --jq .name`) and therefore no users will be effected.

The new parameter may keep the old `id_string` (giving the legacy one a new one instead), for `preset-tool` Lua script compatibility, only if its value range is a superset of the old one's in the same unit, so every old value still resolves to the same real value.
