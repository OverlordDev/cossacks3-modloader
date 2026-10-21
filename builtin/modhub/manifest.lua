-- ModHub: каталог модов и установка с GitHub одной кнопкой.
return {
    id = "modhub",
    name = "ModHub",
    version = "1.0.0",
    author = "modloader",
    description = "Лаунчер модов: каталог (проверенные, сообщества, по ссылке), установка с проверкой sha256 и " ..
                  "экраном прав, обновления и откат. Открыть: кнопка Mod Hub в меню Insert или Ctrl+Shift+H.",
    -- Встроенный компонент (modloader/builtin): грузится всегда. Сама логика — в C++ (core/Hub.cpp), таблица hub.
    client = "client.lua",
    multiplayer = "optional",
}
