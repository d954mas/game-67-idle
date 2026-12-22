export const KIND_DIR = {
  model: "models",
  texture: "textures",
  material: "materials",
  ui: "ui",
  audio: "audio",
  font: "fonts",
  reference: "references",
};

const KIND_ALIASES = { image: "texture", icon: "ui", sprite: "ui", sound: "audio", music: "audio", animation: "model" };

export function canonicalKind(value) {
  const kind = KIND_ALIASES[value] || value;
  if (!Object.hasOwn(KIND_DIR, kind)) throw new Error(`unknown asset kind "${value}"; known: ${Object.keys(KIND_DIR).join(", ")}`);
  return kind;
}
