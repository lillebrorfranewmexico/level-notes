#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/loader/GameEvent.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/modify/EditLevelLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <algorithm>

using namespace geode::prelude;

static std::vector<std::string> allKeys() {
    auto keys = Mod::get()->getSavedValue<std::vector<std::string>>("keys");
    if (keys.empty()) keys.push_back("general");
    return keys;
}

static matjson::Value message(std::string const& role, std::string const& text) {
    return matjson::makeObject({ {"role", role}, {"content", text} });
}

class NotesPopup : public Popup {
    static inline NotesPopup* s_current = nullptr;

    std::string m_key, m_name, m_info, m_answer;
    TextInput* m_note = nullptr;
    TextInput* m_chat = nullptr;
    TextInput* m_ask = nullptr;
    std::vector<CCNode*> m_notesNodes, m_aiNodes;
    std::vector<matjson::Value> m_history;
    async::TaskHolder<web::WebResponse> m_task;
    bool m_busy = false;

    CCNode* button(char const* text, Anchor anchor, CCPoint offset, SEL_MenuHandler fn) {
        auto sprite = ButtonSprite::create(text);
        sprite->setScale(0.6f);
        auto item = CCMenuItemSpriteExtra::create(sprite, this, fn);
        m_buttonMenu->addChildAtPosition(item, anchor, offset);
        return item;
    }

    TextInput* box(CCSize size, char const* hint, float y) {
        auto input = TextInput::createMultiline(size, hint, "notes.fnt"_spr);
        input->setFilter("");
        input->setMaxCharCount(0);
        input->setWrap(true);
        input->setAlignment(geode::Label::Alignment::Left);
        input->setFontScale(Mod::get()->getSettingValue<double>("text-size"));
        m_mainLayer->addChildAtPosition(input, Anchor::Center, ccp(0, y));
        return input;
    }

    void save() {
        std::string text = m_note->getString();
        Mod::get()->setSavedValue("t:" + m_key, text);
        Mod::get()->setSavedValue("n:" + m_key, m_name);
        auto keys = allKeys();
        if (!text.empty() && std::ranges::find(keys, m_key) == keys.end()) {
            keys.push_back(m_key);
            Mod::get()->setSavedValue("keys", keys);
        }
    }

    void load(std::string key, std::string name, std::string info) {
        m_key = key;
        m_name = name;
        m_info = info;
        m_task.cancel();
        m_busy = false;
        m_history.clear();
        m_answer.clear();
        m_chat->setString("", false);
        m_note->setString(Mod::get()->getSavedValue<std::string>("t:" + key), false);
        this->setTitle(m_name);
    }

    bool setup(GJGameLevel* level) {
        if (!Popup::init(420.f, 280.f)) return false;
        s_current = this;

        m_note = box({390.f, 165.f}, "Write your notes here...", 0.f);
        m_note->setCallback([this](std::string const&) { save(); });

        m_chat = box({390.f, 120.f}, "Ask the AI anything", 12.f);
        m_ask = TextInput::create(300.f, "Your question", "notes.fnt"_spr);
        m_ask->setFilter("");
        m_ask->setMaxCharCount(0);
        m_ask->setEnterCallback([this](std::string const&) { onSend(nullptr); });
        m_mainLayer->addChildAtPosition(m_ask, Anchor::Bottom, ccp(-40, 62));

        button("Notes", Anchor::Top, {-45, -45}, menu_selector(NotesPopup::onNotesTab));
        button("AI", Anchor::Top, {45, -45}, menu_selector(NotesPopup::onAITab));
        m_notesNodes = {
            m_note,
            button("< Prev", Anchor::Bottom, {-70, 30}, menu_selector(NotesPopup::onPrev)),
            button("Next >", Anchor::Bottom, {70, 30}, menu_selector(NotesPopup::onNext))
        };
        m_aiNodes = {
            m_chat, m_ask,
            button("Send", Anchor::Bottom, {160, 62}, menu_selector(NotesPopup::onSend)),
            button("Add to note", Anchor::Bottom, {0, 30}, menu_selector(NotesPopup::onAdd))
        };

        if (level) {
            int id = level->m_levelID.value();
            std::string name = level->m_levelName;
            std::string creator = level->m_creatorName;
            load(
                id > 0 ? fmt::format("id{}", id) : "my:" + name,
                name,
                fmt::format(
                    "Level: {} (ID {}), creator: {}, attempts: {}, normal best: {}%, practice best: {}%",
                    name, id, creator, level->m_attempts.value(),
                    level->m_normalPercent.value(), static_cast<int>(level->m_practicePercent)
                )
            );
        }
        else load("general", "General notes", "No level is selected.");

        showTab(false);
        return true;
    }

    void showTab(bool ai) {
        for (auto node : m_notesNodes) node->setVisible(!ai);
        for (auto node : m_aiNodes) node->setVisible(ai);
        m_note->unfocus();
        m_ask->unfocus();
        m_chat->unfocus();
        m_note->setEnabled(!ai);
        m_chat->setEnabled(ai);
        m_ask->setEnabled(ai);
    }

    void onNotesTab(CCObject*) { showTab(false); }
    void onAITab(CCObject*) { showTab(true); }
    void onPrev(CCObject*) { flip(-1); }
    void onNext(CCObject*) { flip(1); }

    void flip(int step) {
        save();
        auto keys = allKeys();
        int count = static_cast<int>(keys.size());
        auto it = std::ranges::find(keys, m_key);
        int index = it == keys.end() ? 0 : static_cast<int>(it - keys.begin());
        auto key = keys[(index + step + count) % count];
        auto name = Mod::get()->getSavedValue<std::string>("n:" + key);
        if (key == "general") name = "General notes";
        load(key, name, "Level: " + name);
    }

    void onSend(CCObject*) {
        std::string question = m_ask->getString();
        if (question.empty() || m_busy) return;

        auto apiKey = Mod::get()->getSettingValue<std::string>("api-key");
        if (apiKey.empty()) {
            m_chat->setString("Add your API key first: Geode menu > Level Notes > settings.", false);
            return;
        }

        matjson::Value messages = matjson::Value::array();
        messages.push(message("system",
            "You are a friendly helper inside a Geometry Dash notes mod. Keep answers short, "
            "suitable for all ages, plain text, no markdown or emoji. If you don't know a "
            "specific level, say so instead of guessing.\n" + m_info +
            "\nThe player's note:\n" + std::string(m_note->getString())));
        for (auto const& old : m_history) messages.push(old);
        messages.push(message("user", question));

        auto body = matjson::makeObject({
            {"model", Mod::get()->getSettingValue<std::string>("model")},
            {"messages", messages}
        });

        web::WebRequest request;
        request.header("Authorization", "Bearer " + apiKey);
        request.bodyJSON(body);

        m_busy = true;
        m_ask->setString("", false);
        m_chat->setString("You: " + question + "\n\nThinking...", false);

        m_task.spawn(
            request.post(Mod::get()->getSettingValue<std::string>("api-url")),
            [this, question](web::WebResponse response) {
                m_busy = false;
                auto const json = response.json().unwrapOr(matjson::Value());
                auto answer = json["choices"][0]["message"]["content"].asString().unwrapOr("");
                if (!response.ok() || answer.empty()) {
                    auto details = response.string().unwrapOr("").substr(0, 200);
                    m_chat->setString(fmt::format("AI error {}: {}", response.code(), details), false);
                    return;
                }
                m_answer = answer;
                m_history.push_back(message("user", question));
                m_history.push_back(message("assistant", answer));
                if (m_history.size() > 10) m_history.erase(m_history.begin(), m_history.begin() + 2);
                m_chat->setString("You: " + question + "\n\nAI: " + answer, false);
            }
        );
    }

    void onAdd(CCObject*) {
        if (m_answer.empty()) return;
        std::string text = m_note->getString();
        if (!text.empty()) text += "\n";
        m_note->setString(text + m_answer, false);
        save();
        showTab(false);
    }

public:
    ~NotesPopup() {
        if (s_current == this) s_current = nullptr;
    }

    void onClose(CCObject* sender) override {
        save();
        (void)Mod::get()->saveData();
        Popup::onClose(sender);
    }

    static void open(GJGameLevel* level) {
        if (s_current) return;
        auto popup = new NotesPopup();
        if (popup->setup(level)) {
            popup->autorelease();
            popup->show();
        }
        else delete popup;
    }
};

static void addNotesButton(CCNode* layer, CCPoint position, SEL_MenuHandler fn) {
    auto sprite = ButtonSprite::create("Notes");
    sprite->setScale(0.55f);
    auto menu = CCMenu::create();
    menu->addChild(CCMenuItemSpriteExtra::create(sprite, layer, fn));
    menu->setPosition(position);
    menu->setID("notes-menu"_spr);
    layer->addChild(menu, 100);
}

static CCSize screen() { return CCDirector::get()->getWinSize(); }

class $modify(NotesMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        addNotesButton(this, {35.f, screen().height / 2}, menu_selector(NotesMenuLayer::onNotes));
        return true;
    }
    void onNotes(CCObject*) { NotesPopup::open(nullptr); }
};

class $modify(NotesLevelInfo, LevelInfoLayer) {
    bool init(GJGameLevel* level, bool challenge) {
        if (!LevelInfoLayer::init(level, challenge)) return false;
        addNotesButton(this, {80.f, screen().height - 22}, menu_selector(NotesLevelInfo::onNotes));
        return true;
    }
    void onNotes(CCObject*) { NotesPopup::open(m_level); }
};

class $modify(NotesEditLevel, EditLevelLayer) {
    bool init(GJGameLevel* level) {
        if (!EditLevelLayer::init(level)) return false;
        addNotesButton(this, {80.f, screen().height - 22}, menu_selector(NotesEditLevel::onNotes));
        return true;
    }
    void onNotes(CCObject*) { NotesPopup::open(m_level); }
};

class $modify(NotesPause, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        addNotesButton(this, {40.f, screen().height - 22}, menu_selector(NotesPause::onNotes));
    }
    void onNotes(CCObject*) {
        if (auto play = PlayLayer::get()) NotesPopup::open(play->m_level);
    }
};

class $modify(NotesEditorPause, EditorPauseLayer) {
    bool init(LevelEditorLayer* editor) {
        if (!EditorPauseLayer::init(editor)) return false;
        addNotesButton(this, {screen().width / 2, 22.f}, menu_selector(NotesEditorPause::onNotes));
        return true;
    }
    void onNotes(CCObject*) {
        if (auto editor = LevelEditorLayer::get()) NotesPopup::open(editor->m_level);
    }
};

static void openInGame() {
    if (auto play = PlayLayer::get()) {
        if (!CCScene::get()->getChildByType<PauseLayer>(0)) play->pauseGame(false);
        NotesPopup::open(play->m_level);
    }
    else if (auto editor = LevelEditorLayer::get()) NotesPopup::open(editor->m_level);
    else NotesPopup::open(nullptr);
}

class $modify(NotesPlay, PlayLayer) {
    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) return false;
        if (Mod::get()->getSettingValue<bool>("level-button")) {
            addNotesButton(m_uiLayer, {35.f, screen().height - 45}, menu_selector(NotesPlay::onNotes));
        }
        return true;
    }
    void onNotes(CCObject*) { openInGame(); }
};

$on_mod(Loaded) {
    listenForKeybindSettingPresses("open-notes", [](Keybind const&, bool down, bool repeat, double) {
        if (down && !repeat) openInGame();
    });
}
