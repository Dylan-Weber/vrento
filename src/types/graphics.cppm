export module vrento:types.graphics;

export namespace vrento
{

enum class BlendMode
{
    Disable,
    Translucent,
    Additive,
    AlphaToCoverage,
    Normal,
    // The blending modes Wallpaper Engine 2.9 added. They are appended so the values above keep
    // their numbers; a renderer maps each to its own blend state.
    Screen,
    Multiply,
    Subtractive,
    Exclusion,
    Lighten,
    Darken,
    Modulate2x,
    NegativeTint,
    InverseMultiply,
    ModulatedAdditive
};
enum class CullMode
{
    None,
    Front,
    Back
};
enum class MeshPrimitive
{
    POINT,
    TRIANGLE
};
enum class FillMode
{
    STRETCH,
    ASPECTFIT,
    ASPECTCROP
};

} // namespace vrento
