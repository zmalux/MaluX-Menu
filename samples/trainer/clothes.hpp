#pragma once
// Appearance > Change clothes (2026-12-22, Malu: "no editor de roupas facilite a mudanca"): the garments by kind, their
// names in Portuguese, their colours, and what cannot be worn together. Nothing here talks to the game.
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace trainer::clothes {

// The game's clothing categories (kMenyooWardrobe's fourth column).
inline constexpr std::uint32_t kTShirt = 0xB7174333u, kTank = 0x3F50F104u, kShirt = 0x1B3E549Cu, kSweat = 0x690FFEE0u, kHoodie = 0x70D4BE6Au,
                               kJacket = 0xB82D0DBAu, kVest = 0x485EE834u, kDress = 0xE067789Fu, kPants = 0x1D4C528Au, kShorts = 0x917311A8u,
                               kSkirt = 0xA0E3AB7Fu, kShoes = 0xD7C6BADDu, kBoots = 0x777EC6EFu, kHair = 0x864B03AEu, kHat = 0x9925C067u,
                               kShades = 0xD49A5421u, kMask = 0x7505EF42u, kBeard = 0x44D2709Fu, kStubble = 0x129C4311u, kMustache = 0x1A19EE85u,
                               kGloves = 0xEABE0032u, kWatch = 0x7FE84E9Eu, kBra = 0xA997270Cu, kUnder = 0x768BC00Au;

struct ClothKind {
    const char* section;  // "" : under the same heading as the one before
    const char* title;
    std::uint32_t cats[2];
};
inline constexpr ClothKind kKinds[] = {
    {"Top", "T-shirts", {kTShirt}},      {"", "Tank tops and crop tops", {kTank}}, {"", "Shirts", {kShirt}},
    {"", "Sweatshirts", {kSweat}},       {"", "Hoodies", {kHoodie}},               {"", "Jackets and vests", {kJacket, kVest}},
    {"Bottom", "Dresses", {kDress}},     {"", "Skirts", {kSkirt}},                 {"", "Shorts", {kShorts}},
    {"", "Trousers", {kPants}},          {"Feet", "Shoes and sneakers", {kShoes}}, {"", "Boots", {kBoots}},
    {"Head", "Hair", {kHair}},           {"", "Hats and caps", {kHat}},            {"", "Glasses", {kShades}},
    {"", "Masks", {kMask}},              {"", "Beard", {kBeard, kStubble}},        {"", "Moustache", {kMustache}},
    {"Details", "Gloves", {kGloves}},    {"", "Watches", {kWatch}},                {"", "Bras and bikini tops", {kBra}},
    {"", "Underwear and swimwear", {kUnder}},
};

// What comes off when a garment of `cat` goes on: its own kind, and what is worn in its place.
inline std::vector<std::uint32_t> Replaces(std::uint32_t cat) {
    static const std::vector<std::uint32_t> kTorso{kTShirt, kTank, kShirt, kSweat}, kOuter{kHoodie, kJacket, kVest}, kLegs{kPants, kShorts, kSkirt},
        kFeet{kShoes, kBoots}, kFace{kBeard, kStubble};
    auto in = [cat](const std::vector<std::uint32_t>& v) { for (std::uint32_t c : v) if (c == cat) return true; return false; };
    if (cat == kDress) {
        std::vector<std::uint32_t> all{kDress};
        all.insert(all.end(), kTorso.begin(), kTorso.end());
        all.insert(all.end(), kLegs.begin(), kLegs.end());
        return all;
    }
    for (const auto* set : {&kTorso, &kLegs})
        if (in(*set)) { std::vector<std::uint32_t> v = *set; v.push_back(kDress); return v; }
    for (const auto* set : {&kOuter, &kFeet, &kFace})
        if (in(*set)) return *set;
    return {cat};
}

struct ClothColour {
    const char* en;         // the word in the game list's names
    const char *ptM, *ptF;  // the Portuguese adjective
};
inline constexpr ClothColour kColours[] = {
    {"Black", "preto", "preta"},     {"White", "branco", "branca"},   {"Grey", "cinza", "cinza"},          {"Silver", "prateado", "prateada"},
    {"Red", "vermelho", "vermelha"}, {"Pink", "rosa", "rosa"},        {"Purple", "roxo", "roxa"},          {"Blue", "azul", "azul"},
    {"Navy", "azul-marinho", "azul-marinho"}, {"Green", "verde", "verde"}, {"Olive", "verde-oliva", "verde-oliva"},
    {"Yellow", "amarelo", "amarela"}, {"Gold", "dourado", "dourada"}, {"Orange", "laranja", "laranja"},    {"Brown", "marrom", "marrom"},
    {"Khaki", "c\u00E1qui", "c\u00E1qui"}, {"Beige", "bege", "bege"}, {"Cream", "creme", "creme"},
};
inline constexpr int kColourCount = static_cast<int>(std::size(kColours));

inline std::vector<std::string> Words(std::string_view s) {
    std::vector<std::string> out;
    for (std::size_t i = 0; i < s.size();) {
        while (i < s.size() && s[i] == ' ') ++i;
        std::size_t j = s.find(' ', i);
        if (j == std::string_view::npos) j = s.size();
        if (j > i) out.emplace_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}
// The colour in a garment's name (index into kColours), kColourCount when it names none.
inline int ColourOf(std::string_view name) {
    for (const std::string& w : Words(name))
        for (int i = 0; i < kColourCount; ++i)
            if (w == kColours[i].en) return i;
    return kColourCount;
}

// "Black Branded Tank Top #02" -> "Regata preta de marca 2". Every name of the list is made of these words (checked by
// the tests: Pt() gives "" for a word it does not know, and the English name is shown).
inline std::string Pt(std::string_view name) {
    struct Noun { const char *en, *pt; bool f; };
    static constexpr Noun kNouns[] = {  // longest first where one ends another
        {"Casual Tank Top", "Regata casual", true}, {"Tank Top", "Regata", true},
        {"Crop T-Shirt", "Camiseta cropped", true}, {"Crewneck T-Shirt", "Camiseta gola redonda", true}, {"Polo T-Shirt", "Camisa polo", true},
        {"Henley T-Shirt", "Camiseta henley", true}, {"Raglan T-Shirt", "Camiseta raglan", true}, {"V-Neck T-Shirt", "Camiseta gola V", true},
        {"T-Shirt", "Camiseta", true},
        {"Dress Shirt", "Camisa social", true}, {"Crop Shirt", "Camisa cropped", true}, {"Crewneck Sweatshirt", "Moletom gola redonda", false},
        {"Sweatshirt", "Moletom", false}, {"Shirt", "Camisa", true},
        {"Zip Hoodie", "Moletom de z\u00EDper com capuz", false}, {"Crewneck Hoodie", "Moletom gola redonda com capuz", false},
        {"Pullover Hoodie", "Moletom com capuz", false}, {"Hoodie", "Moletom com capuz", false},
        {"Denim Jacket", "Jaqueta jeans", true}, {"Biker Jacket", "Jaqueta de motoqueiro", true}, {"Blazer Jacket", "Blazer", false},
        {"Bomber Jacket", "Jaqueta bomber", true}, {"Cardigan Jacket", "Cardig\u00E3", false}, {"Suit Jacket", "Palet\u00F3", false},
        {"Track Jacket", "Jaqueta esportiva", true}, {"Jacket", "Jaqueta", true}, {"Vest", "Colete", false},
        {"Cargo Pants", "Cal\u00E7""a cargo", true}, {"Cropped Pants", "Cal\u00E7""a capri", true}, {"Denim Pants", "Cal\u00E7""a jeans", true},
        {"Dress Pants", "Cal\u00E7""a social", true}, {"Track Pants", "Cal\u00E7""a esportiva", true}, {"Work Pants", "Cal\u00E7""a de trabalho", true},
        {"Pants", "Cal\u00E7""a", true},
        {"Cargo Shorts", "Short cargo", false}, {"Track Shorts", "Short esportivo", false}, {"Denim Shorts", "Short jeans", false},
        {"Swim Shorts", "Short de banho", false}, {"Work Shorts", "Short de trabalho", false}, {"Shorts", "Short", false},
        {"Tube Skirt", "Saia justa", true}, {"Pencil Skirt", "Saia l\u00E1pis", true}, {"Skirt", "Saia", true},
        {"Cocktail Dress", "Vestido de festa", false}, {"Mini Dress", "Vestido curto", false}, {"Wrap Dress", "Vestido transpassado", false},
        {"Dress Watch", "Rel\u00F3gio social", false}, {"Dress", "Vestido", false}, {"Watch", "Rel\u00F3gio", false},
        {"Sneakers Shoes", "T\u00EAnis", false}, {"Oxford Shoes", "Sapato oxford", false}, {"Shoes", "Sapato", false},
        {"Biker Boots", "Bota de motoqueiro", true}, {"Work Boots", "Bota de trabalho", true}, {"Cowboy Boots", "Bota de cowboy", true},
        {"Boots", "Bota", true},
        {"Beanie Hat", "Gorro", false}, {"Bucket Hat", "Chap\u00E9u bucket", false}, {"Cap Hat", "Bon\u00E9", false},
        {"Cowboy Hat", "Chap\u00E9u de cowboy", false}, {"Fedora Hat", "Chap\u00E9u fedora", false}, {"Uniform Hat", "Quepe de uniforme", false},
        {"Visor Hat", "Viseira", true}, {"Hat", "Chap\u00E9u", false},
        {"Round Shades", "\u00D3""culos redondo", false}, {"Sports Shades", "\u00D3""culos esportivo", false},
        {"Square Shades", "\u00D3""culos quadrado", false}, {"Wrap Shades", "\u00D3""culos curvado", false},
        {"Shield Shades", "\u00D3""culos m\u00E1scara", false}, {"Shades", "\u00D3""culos", false},
        {"Full Mask", "M\u00E1scara inteira", true}, {"Mask", "M\u00E1scara", true},
        {"Work Gloves", "Luva de trabalho", true}, {"Gloves", "Luva", true},
        {"Bikini Bra", "Top de biqu\u00EDni", false}, {"Bra", "Suti\u00E3", false},
        {"Boxers Underwear", "Cueca boxer", true}, {"Briefs Underwear", "Cueca", true}, {"Swimwear Underwear", "Roupa de banho", true},
        {"Thong Underwear", "Fio dental", false}, {"Underwear", "Roupa \u00EDntima", true},
        {"Full Beard", "Barba cheia", true}, {"Goatee Beard", "Cavanhaque", false}, {"Pencil Beard", "Barba fininha", true}, {"Beard", "Barba", true},
        {"Chevron Mustache", "Bigode chevron", false}, {"Mustache", "Bigode", false}, {"Stubble", "Barba por fazer", true},
        {"Top Knot Hairstyle", "Cabelo com coque alto", false}, {"Bun Hairstyle", "Cabelo com coque", false},
        {"Ponytail Hairstyle", "Cabelo com rabo de cavalo", false}, {"Pigtails Hairstyle", "Cabelo com maria-chiquinha", false},
        {"Cornrows Hairstyle", "Tran\u00E7""as nag\u00F4", true}, {"Dreadlocks Hairstyle", "Cabelo com dreads", false},
        {"Afro Hairstyle", "Cabelo afro", false}, {"Bob Hairstyle", "Cabelo chanel", false}, {"Buzzcut Hairstyle", "Cabelo raspado", false},
        {"Mullet Hairstyle", "Cabelo mullet", false}, {"Pixie Hairstyle", "Cabelo pixie", false}, {"Mohawk Hairstyle", "Cabelo moicano", false},
        {"Pompadour Hairstyle", "Cabelo com topete pompadour", false}, {"Quiff Hairstyle", "Cabelo com topete", false},
        {"Spiky Hairstyle", "Cabelo espetado", false}, {"Hairstyle", "Cabelo", false},
    };
    static constexpr ClothColour kStyles[] = {
        {"Branded", "de marca", "de marca"}, {"Patterned", "com estampa", "com estampa"}, {"Graphic", "com desenho", "com desenho"},
        {"Striped", "listrado", "listrada"}, {"Satin", "de cetim", "de cetim"}, {"Silk", "de seda", "de seda"}, {"Velvet", "de veludo", "de veludo"},
        {"Leather", "de couro", "de couro"}, {"Suede", "de camur\u00E7""a", "de camur\u00E7""a"}, {"Linen", "de linho", "de linho"},
        {"Lace", "de renda", "de renda"}, {"Denim", "jeans", "jeans"}, {"Casual", "casual", "casual"}, {"Tactical", "t\u00E1tico", "t\u00E1tica"},
        {"Cropped", "cropped", "cropped"}, {"Long", "longo", "longa"}, {"Medium", "m\u00E9""dio", "m\u00E9""dia"}, {"Short", "curto", "curta"},
    };
    std::string number;
    if (const std::size_t at = name.find(" #"); at != std::string_view::npos) {
        std::string_view n = name.substr(at + 2);
        while (n.size() > 1 && n[0] == '0') n.remove_prefix(1);
        number = " " + std::string(n);
        name = name.substr(0, at);
    }
    for (const Noun& noun : kNouns) {
        // the noun's words, in order, with the colour and style words anywhere before the last one
        const std::vector<std::string> want = Words(noun.en);
        std::vector<std::string> rest;
        std::size_t k = 0;
        for (const std::string& w : Words(name)) {
            if (k < want.size() && w == want[k]) ++k;
            else rest.push_back(w);
        }
        if (k != want.size()) continue;
        std::string colour, style;
        bool known = true;
        for (const std::string& w : rest) {
            bool hit = false;
            for (const ClothColour& c : kColours)
                if (w == c.en) colour += std::string(" ") + (noun.f ? c.ptF : c.ptM), hit = true;
            for (const ClothColour& c : kStyles)
                if (!hit && w == c.en) style += std::string(" ") + (noun.f ? c.ptF : c.ptM), hit = true;
            known = known && hit;
        }
        if (known) return noun.pt + colour + style + number;
    }
    return {};
}

}  // namespace trainer::clothes
