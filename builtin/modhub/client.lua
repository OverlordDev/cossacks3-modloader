-- ModHub — клиентская половина: только горячая клавиша.
--
-- Каталог, скачивание, проверка и установка живут в C++ (core/Hub.cpp, таблица hub). Страница
-- web/hub.html — интерфейс к ней. Из консоли можно и без страницы:
--   .lua show(hub.catalog{})            -- что есть в каталоге
--   .lua show(hub.prepare{repo="owner/repo"})   -- начать установку (вернёт номер задачи)
--   .lua show(hub.job{id=1})            -- как идёт
-- Вся документация: HUB.md в репозитории модлоадера.

input.bind("Ctrl+Shift+H", function()
    if web.isOpen() and web.url():find("/modhub/web/", 1, true) then
        web.close()
    else
        web.open("hub")
    end
end)
