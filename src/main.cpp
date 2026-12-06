#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/RetryLevelLayer.hpp>
#include <Geode/modify/EditLevelLayer.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/modify/LevelSelectLayer.hpp>
#include <Geode/modify/FLAlertLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/EndLevelLayer.hpp>
#include <Geode/modify/CCActionInterval.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/cocos/CCDirector.h>
#include <chrono>

using namespace geode::prelude;

namespace {
    using Clock = std::chrono::steady_clock;
    Clock::time_point lastSchedulerTick;
    float realFrameTime = 0.f;
    WeakRef<RetryLevelLayer> realTimeRetryLayer;

    bool ignoreSpeedhack() {
        return Mod::get()->getSettingValue<bool>("death-screen-real-time");
    }

    void trackRetryLayer(RetryLevelLayer* layer) {
        if (layer && ignoreSpeedhack()) realTimeRetryLayer = layer;
    }

    RetryLevelLayer* createRetryLayer() {
#ifdef GEODE_IS_MACOS
        // this is supplied automatically on windows/android, but not macos
        auto layer = new RetryLevelLayer();
        if (layer->init(" ", 230.f, true)) {
            layer->autorelease();
            return layer;
        }
        delete layer;
        return nullptr;
#else
        return RetryLevelLayer::create();
#endif
    }

    void replayFromRetryLayer(RetryLevelLayer* layer) {
#ifdef GEODE_IS_IOS
        // ios does not support RetryLevelLayer::onReplay yet
        if (!layer->m_mainMenu) return;
        cocos2d::CCMenuItem* retryButton = nullptr;
        float leftmost = FLT_MAX;
        for (auto node : layer->m_mainMenu->getChildrenExt<cocos2d::CCNode*>()) {
            auto item = typeinfo_cast<cocos2d::CCMenuItem*>(node);
            if (item && item->isVisible() && item->isEnabled() && item->boundingBox().getMidX() < leftmost) {
                leftmost = item->boundingBox().getMidX();
                retryButton = item;
            }
        }
        if (retryButton) retryButton->activate();
#else
        layer->onReplay(nullptr);
#endif
    }
}

class $modify(NoAutoRetryPlusScheduler, cocos2d::CCScheduler) {
    void update(float dt) {
        auto now = Clock::now();
        realFrameTime = lastSchedulerTick == Clock::time_point{}
            ? 0.f : std::chrono::duration<float>(now - lastSchedulerTick).count();
        lastSchedulerTick = now;
        CCScheduler::update(dt);
    }
};

class $modify(NoAutoRetryPlusActionInterval, cocos2d::CCActionInterval) {
    void step(float dt) override {
        if (realTimeRetryLayer.valid() && ignoreSpeedhack()) {
            auto layer = realTimeRetryLayer.lock();
            for (auto node = this->getTarget(); node; node = node->getParent()) {
                if (node == layer.data()) {
                    dt = realFrameTime;
                    break;
                }
            }
        }
        CCActionInterval::step(dt);
    }
};

class $modify(NoAutoRetryPlusPlayLayer, PlayLayer) {
public:
    struct Fields {
        bool deathScreenScheduledOrShown = false;
        bool deathScreenCanceled = false;
        bool managedNormalDeath = false;
        bool showingManagedDeath = false;
        float elapsedGameTime = 0.f;
        Clock::time_point deathTime;
        Clock::time_point pausedAt;
    };

private:
    bool isPracticeDeathScreenEnabled() const {
        auto mod = Mod::get();
        if (!mod) return true;
        if (!mod->hasSetting("practice-death-screen")) return true;
        return mod->getSettingValue<bool>("practice-death-screen");
    }

    bool isPracticeCursorForced() const {
        auto mod = Mod::get();
        if (!mod) return true;
        if (!mod->hasSetting("force-practice-cursor")) return true;
        return mod->getSettingValue<bool>("force-practice-cursor");
    }

    void clearDeathScreenState() {
        this->unschedule(schedule_selector(NoAutoRetryPlusPlayLayer::onPracticeDeathDelay));
        m_fields->deathScreenScheduledOrShown = false;
        m_fields->deathScreenCanceled = false;
        m_fields->managedNormalDeath = false;
        m_fields->showingManagedDeath = false;
        m_fields->pausedAt = {};
    }

    bool hasRetryLayerChild() {
        auto children = this->getChildren();
        if (!children) return false;

        for (auto node : CCArrayExt<cocos2d::CCNode*>(children)) {
            if (!node) continue;

            if (typeinfo_cast<RetryLevelLayer*>(node)) {
                return true;
            }
        }
        return false;
    }

public:
    bool createRetryLayerOnce() {
        if (!m_isPracticeMode) return false;

        if (!m_player1 || !m_player1->m_isDead) {
            return false;
        }

        auto layer = createRetryLayer();
        if (!layer) return false;

        this->addChild(layer, 100);
        layer->enterLayer();
        trackRetryLayer(layer);

        if (isPracticeCursorForced()) {
            if (auto director = cocos2d::CCDirector::sharedDirector()) {
                if (auto gl = director->getOpenGLView()) {
#ifdef GEODE_IS_WINDOWS
                    gl->showCursor(true);
#endif
                }
            }
        }

        return true;
    }

    void onPracticeDeathDelay(float dt) {
        if (!m_fields->deathScreenCanceled && m_isPracticeMode && !isPracticeDeathScreenEnabled()) {
            clearDeathScreenState();
            return;
        }

        if (!m_fields->deathScreenScheduledOrShown) {
            return;
        }

        if (!m_player1 || !m_player1->m_isDead) {
            clearDeathScreenState();
            return;
        }
        if (m_isPaused) return;
        m_fields->elapsedGameTime += dt;
        auto delay = Mod::get()->getSettingValue<int64_t>("death-screen-delay-ms") / 1000.0;
        auto elapsed = ignoreSpeedhack()
            ? std::chrono::duration<double>(Clock::now() - m_fields->deathTime).count()
            : m_fields->elapsedGameTime;
        if (elapsed < delay) return;

        if (m_fields->deathScreenCanceled) {
            this->resetLevel();
            return;
        }

        if (m_isPracticeMode) {
            if (!createRetryLayerOnce()) return;
        } else {
#if !defined(GEODE_IS_MACOS) && !defined(GEODE_IS_IOS)
            m_fields->showingManagedDeath = true;
            PlayLayer::showRetryLayer();
            m_fields->showingManagedDeath = false;
            if (auto children = this->getChildren()) {
                for (auto node : CCArrayExt<cocos2d::CCNode*>(children)) {
                    if (auto layer = typeinfo_cast<RetryLevelLayer*>(node)) trackRetryLayer(layer);
                }
            }
#else
            clearDeathScreenState();
            return;
#endif
        }
        this->unschedule(schedule_selector(NoAutoRetryPlusPlayLayer::onPracticeDeathDelay));
    }

    void scheduleDeathScreen() {
        m_fields->deathScreenScheduledOrShown = true;
        m_fields->elapsedGameTime = 0.f;
        m_fields->deathTime = Clock::now();
        this->schedule(schedule_selector(NoAutoRetryPlusPlayLayer::onPracticeDeathDelay));
    }

    void resetLevel() {
        clearDeathScreenState();
        PlayLayer::resetLevel();
    }

    void resetLevelFromStart() {
        clearDeathScreenState();
        PlayLayer::resetLevelFromStart();
    }

    void onQuit() {
        clearDeathScreenState();
        PlayLayer::onQuit();
    }

    void togglePracticeMode(bool on) {
        clearDeathScreenState();
        PlayLayer::togglePracticeMode(on);
    }

    void pauseGame(bool unfocused) {
        PlayLayer::pauseGame(unfocused);
        if (m_isPaused && m_fields->deathScreenScheduledOrShown && !hasRetryLayerChild()) {
            if (Mod::get()->getSettingValue<bool>("cancel-death-screen-on-pause")) {
                m_fields->deathScreenCanceled = true;
            }
            if (m_fields->pausedAt == Clock::time_point{}) {
                m_fields->pausedAt = Clock::now();
            }
        }
    }

    void resume() {
        if (m_fields->pausedAt != Clock::time_point{}) {
            m_fields->deathTime += Clock::now() - m_fields->pausedAt;
            m_fields->pausedAt = {};
        }
        PlayLayer::resume();
    }

#if !defined(GEODE_IS_MACOS) && !defined(GEODE_IS_IOS)
    void showRetryLayer() {
        if (m_fields->deathScreenCanceled) return;
        if (m_fields->managedNormalDeath && !m_fields->showingManagedDeath) return;
        if (m_player1 && !m_player1->m_isDead) {
            return;
        }

        if (!m_isPracticeMode || !isPracticeDeathScreenEnabled()) {
            if (hasRetryLayerChild()) {
                return;
            }
            PlayLayer::showRetryLayer();
            if (auto children = this->getChildren()) {
                for (auto node : CCArrayExt<cocos2d::CCNode*>(children)) {
                    if (auto layer = typeinfo_cast<RetryLevelLayer*>(node)) trackRetryLayer(layer);
                }
            }
            return;
        }

        if (m_fields->deathScreenScheduledOrShown) {
            return;
        }
        scheduleDeathScreen();
    }
#endif

    void delayedResetLevel() {
        if (m_isPracticeMode &&
            isPracticeDeathScreenEnabled() &&
            (m_fields->deathScreenScheduledOrShown || hasRetryLayerChild())) {
            return;
        }
        PlayLayer::delayedResetLevel();
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        bool wasDead = m_player1 && m_player1->m_isDead;
        PlayLayer::destroyPlayer(player, object);

        if (wasDead || !m_player1 || !m_player1->m_isDead) return;
        if (m_isPracticeMode && isPracticeDeathScreenEnabled()) {
            if (!m_fields->deathScreenScheduledOrShown) scheduleDeathScreen();
#if !defined(GEODE_IS_MACOS) && !defined(GEODE_IS_IOS)
        } else if (!m_isPracticeMode && !GameManager::sharedState()->getGameVariable(GameVar::AutoRetry)) {
            m_fields->managedNormalDeath = true;
            scheduleDeathScreen();
#endif
        }
    }
};

// up arrow spacebar functionality helper

bool shouldMapUpArrow(cocos2d::enumKeyCodes key) {
    if (key != cocos2d::enumKeyCodes::KEY_Up) return false;

    auto mod = Mod::get();
    if (!mod || !mod->hasSetting("up-arrow-retry")) return true;

    return mod->getSettingValue<bool>("up-arrow-retry");
}

bool shouldRetryOnAnyClick() {
    auto mod = Mod::get();
    if (!mod || !mod->hasSetting("click-anywhere-retry")) return false;

    return mod->getSettingValue<bool>("click-anywhere-retry");
}

bool isInstantRetryEnabled() {
    auto mod = Mod::get();
    if (!mod || !mod->hasSetting("instant-retry")) return false;

    return mod->getSettingValue<bool>("instant-retry");
}

class ClickAnywhereRetryProxy : public cocos2d::CCLayer {
public:
    RetryLevelLayer* m_owner = nullptr;

    static ClickAnywhereRetryProxy* create(RetryLevelLayer* owner) {
        auto ret = new ClickAnywhereRetryProxy();
        if (ret && ret->init(owner)) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    bool init(RetryLevelLayer* owner) {
        if (!CCLayer::init()) return false;
        m_owner = owner;
        this->setTouchEnabled(true);
        return true;
    }

    void registerWithTouchDispatcher() override {
        if (auto director = cocos2d::CCDirector::sharedDirector()) {
            if (auto dispatcher = director->getTouchDispatcher()) {
                dispatcher->addTargetedDelegate(this, -2000, true);
            }
        }
    }

    bool isTouchOverMenuButton(cocos2d::CCTouch* touch) {
        if (!m_owner) return false;
        
        auto menu = m_owner->m_mainMenu;
        if (!menu) return false;

        auto touchPos = touch->getLocation();
        
        cocos2d::CCRect menuBtnBox;
        bool found = false;

        float maxCenterX = -FLT_MAX;
        for (auto node : menu->getChildrenExt<cocos2d::CCNode*>()) {
            if (!node || !node->isVisible()) continue;

            auto box = node->boundingBox();
            auto menuPos = menu->getPosition();
            box.origin.x += menuPos.x;
            box.origin.y += menuPos.y;

            float centerX = box.getMidX();
            if (centerX > maxCenterX) {
                maxCenterX = centerX;
                menuBtnBox = box;
                found = true;
            }
        }

        if (found && menuBtnBox.containsPoint(touchPos)) {
            return true;
        }
        
        return false;
    }

    bool ccTouchBegan(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override {
        if (!m_owner || !shouldRetryOnAnyClick()) {
            return false;
        }

        if (isTouchOverMenuButton(touch)) {
            return false;
        }

        if (isInstantRetryEnabled()) {
            replayFromRetryLayer(m_owner);
        }

        return true;
    }

    void ccTouchEnded(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override {
        if (m_owner && shouldRetryOnAnyClick() && !isInstantRetryEnabled() && !isTouchOverMenuButton(touch)) {
            replayFromRetryLayer(m_owner);
        }
    }
};

class InstantRetryButtonProxy : public cocos2d::CCLayer {
public:
    RetryLevelLayer* m_owner = nullptr;

    static InstantRetryButtonProxy* create(RetryLevelLayer* owner) {
        auto ret = new InstantRetryButtonProxy();
        if (ret && ret->init(owner)) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    bool init(RetryLevelLayer* owner) {
        if (!CCLayer::init()) return false;
        m_owner = owner;
        this->setTouchEnabled(true);
        return true;
    }

    void registerWithTouchDispatcher() override {
        if (auto director = cocos2d::CCDirector::sharedDirector()) {
            if (auto dispatcher = director->getTouchDispatcher()) {
                dispatcher->addTargetedDelegate(this, -2000, true);
            }
        }
    }

    bool isTouchOverRetryButton(cocos2d::CCTouch* touch) {
        if (!m_owner || !m_owner->m_mainMenu) return false;

        auto touchPos = touch->getLocation();
        auto menu = m_owner->m_mainMenu;

        cocos2d::CCRect retryBtnBox;
        bool found = false;

        float minCenterX = FLT_MAX;
        for (auto node : menu->getChildrenExt<cocos2d::CCNode*>()) {
            if (!node || !node->isVisible()) continue;

            auto box = node->boundingBox();
            auto menuPos = menu->getPosition();
            box.origin.x += menuPos.x;
            box.origin.y += menuPos.y;

            float centerX = box.getMidX();
            if (centerX < minCenterX) {
                minCenterX = centerX;
                retryBtnBox = box;
                found = true;
            }
        }

        if (found && retryBtnBox.containsPoint(touchPos)) {
            return true;
        }

        return false;
    }

    bool ccTouchBegan(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override {
        if (!m_owner || !isInstantRetryEnabled()) {
            return false;
        }

        if (isTouchOverRetryButton(touch)) {
            replayFromRetryLayer(m_owner);
            return true;
        }

        return false;
    }
};

// up arrow spacebar functionality and click anywhere/instant retry shizzle

class $modify(NoAutoRetryPlusRetryLevelLayer, RetryLevelLayer) {
public:

#if defined(GEODE_IS_MACOS) || defined(GEODE_IS_IOS)
    void showLayer(bool instant) override {
        trackRetryLayer(this);
        RetryLevelLayer::showLayer(instant);
    }
#endif

    void customSetup() override {
        RetryLevelLayer::customSetup();

        bool clickAnywhereOn = shouldRetryOnAnyClick();
        bool instantRetryOn = isInstantRetryEnabled();

        if (clickAnywhereOn) {
            if (auto proxy = ClickAnywhereRetryProxy::create(this)) {
                this->addChild(proxy, 9999);
            }
        } else if (instantRetryOn) {
            if (auto proxy = InstantRetryButtonProxy::create(this)) {
                this->addChild(proxy, 9999);
            }
        }
    }

    void keyDown(cocos2d::enumKeyCodes key, double timestamp) override {
        if (shouldMapUpArrow(key)) {
            key = cocos2d::enumKeyCodes::KEY_Space;
        }
        RetryLevelLayer::keyDown(key, timestamp);
    }

    bool ccTouchBegan(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override {
        return RetryLevelLayer::ccTouchBegan(touch, event);
    }

    void ccTouchEnded(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override {
        RetryLevelLayer::ccTouchEnded(touch, event);
    }
};

class $modify(NoAutoRetryPlusLevelInfoLayer, LevelInfoLayer) {
public:
    void keyDown(cocos2d::enumKeyCodes key, double timestamp) override {
        if (shouldMapUpArrow(key)) {
            key = cocos2d::enumKeyCodes::KEY_Space;
        }
        LevelInfoLayer::keyDown(key, timestamp);
    }
};

class $modify(NoAutoRetryPlusLevelSelectLayer, LevelSelectLayer) {
public:
    void keyDown(cocos2d::enumKeyCodes key, double timestamp) override {
        if (shouldMapUpArrow(key)) {
            key = cocos2d::enumKeyCodes::KEY_Space;
        }
        LevelSelectLayer::keyDown(key, timestamp);
    }
};

class $modify(NoAutoRetryPlusEditLevelLayer, EditLevelLayer) {
public:
    void keyDown(cocos2d::enumKeyCodes key, double timestamp) override {
        if (shouldMapUpArrow(key)) {
            key = cocos2d::enumKeyCodes::KEY_Space;
        }
        EditLevelLayer::keyDown(key, timestamp);
    }
};

class $modify(NoAutoRetryPlusFLAlertLayer, FLAlertLayer) {
public:
    void keyDown(cocos2d::enumKeyCodes key, double timestamp) override {
        if (shouldMapUpArrow(key)) {
            key = cocos2d::enumKeyCodes::KEY_Space;
        }
        FLAlertLayer::keyDown(key, timestamp);
    }
};

class $modify(NoAutoRetryPlusMenuLayer, MenuLayer) {
public:
    void keyDown(cocos2d::enumKeyCodes key, double timestamp) override {
        if (shouldMapUpArrow(key)) {
            key = cocos2d::enumKeyCodes::KEY_Space;
        }
        MenuLayer::keyDown(key, timestamp);
    }
};

class $modify(NoAutoRetryPlusPauseLayer, PauseLayer) {
public:
    void keyDown(cocos2d::enumKeyCodes key, double timestamp) override {
        if (shouldMapUpArrow(key)) {
            key = cocos2d::enumKeyCodes::KEY_Space;
        }
        PauseLayer::keyDown(key, timestamp);
    }
};

class ClickAnywhereCompleteScreenProxy : public cocos2d::CCLayer {
public:
    EndLevelLayer* m_owner = nullptr;

    static ClickAnywhereCompleteScreenProxy* create(EndLevelLayer* owner) {
        auto ret = new ClickAnywhereCompleteScreenProxy();
        if (ret && ret->init(owner)) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    bool init(EndLevelLayer* owner) {
        if (!CCLayer::init()) return false;
        m_owner = owner;
        this->setTouchEnabled(true);
        return true;
    }

    void registerWithTouchDispatcher() override {
        if (auto director = cocos2d::CCDirector::sharedDirector()) {
            if (auto dispatcher = director->getTouchDispatcher()) {
                dispatcher->addTargetedDelegate(this, -2000, true);
            }
        }
    }

    bool isTouchOverButton(cocos2d::CCTouch* touch) {
        if (!m_owner) return false;
        
        auto menu = m_owner->m_sideMenu;
        if (!menu) return false;

        auto touchPos = touch->getLocation();
        
        for (auto node : menu->getChildrenExt<cocos2d::CCNode*>()) {
            if (!node || !node->isVisible()) continue;

            auto box = node->boundingBox();
            auto menuPos = menu->getPosition();
            box.origin.x += menuPos.x;
            box.origin.y += menuPos.y;

            if (box.containsPoint(touchPos)) {
                return true;
            }
        }
        
        return false;
    }

    bool ccTouchBegan(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override {
        if (!m_owner || !shouldRetryOnAnyClick()) {
            return false;
        }

        if (isTouchOverButton(touch)) {
            return false;
        }

        if (isInstantRetryEnabled()) {
            m_owner->onReplay(nullptr);
        }

        return true;
    }

    void ccTouchEnded(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override {
        if (m_owner && shouldRetryOnAnyClick() && !isInstantRetryEnabled() && !isTouchOverButton(touch)) {
            m_owner->onReplay(nullptr);
        }
    }
};

class InstantRetryCompleteButtonProxy : public cocos2d::CCLayer {
public:
    EndLevelLayer* m_owner = nullptr;

    static InstantRetryCompleteButtonProxy* create(EndLevelLayer* owner) {
        auto ret = new InstantRetryCompleteButtonProxy();
        if (ret && ret->init(owner)) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    bool init(EndLevelLayer* owner) {
        if (!CCLayer::init()) return false;
        m_owner = owner;
        this->setTouchEnabled(true);
        return true;
    }

    void registerWithTouchDispatcher() override {
        if (auto director = cocos2d::CCDirector::sharedDirector()) {
            if (auto dispatcher = director->getTouchDispatcher()) {
                dispatcher->addTargetedDelegate(this, -2000, true);
            }
        }
    }

    bool isTouchOverRetryButton(cocos2d::CCTouch* touch) {
        if (!m_owner || !m_owner->m_sideMenu) return false;

        auto touchPos = touch->getLocation();
        auto menu = m_owner->m_sideMenu;

        cocos2d::CCRect retryBtnBox;
        bool found = false;

        float minCenterX = FLT_MAX;
        for (auto node : menu->getChildrenExt<cocos2d::CCNode*>()) {
            if (!node || !node->isVisible()) continue;

            auto box = node->boundingBox();
            auto menuPos = menu->getPosition();
            box.origin.x += menuPos.x;
            box.origin.y += menuPos.y;

            float centerX = box.getMidX();
            if (centerX < minCenterX) {
                minCenterX = centerX;
                retryBtnBox = box;
                found = true;
            }
        }

        if (found && retryBtnBox.containsPoint(touchPos)) {
            return true;
        }

        return false;
    }

    bool ccTouchBegan(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override {
        if (!m_owner || !isInstantRetryEnabled()) {
            return false;
        }

        if (isTouchOverRetryButton(touch)) {
            m_owner->onReplay(nullptr);
            return true;
        }

        return false;
    }
};

class $modify(NoAutoRetryPlusEndLevelLayer, EndLevelLayer) {
public:
    void customSetup() override {
        EndLevelLayer::customSetup();

        bool clickAnywhereOn = shouldRetryOnAnyClick();
        bool instantRetryOn = isInstantRetryEnabled();
        
        if (clickAnywhereOn) {
            if (auto proxy = ClickAnywhereCompleteScreenProxy::create(this)) {
                this->addChild(proxy, 9999);
            }
        } else if (instantRetryOn) {
            if (auto proxy = InstantRetryCompleteButtonProxy::create(this)) {
                this->addChild(proxy, 9999);
            }
        }
    }

    void keyDown(cocos2d::enumKeyCodes key, double timestamp) override {
        if (shouldMapUpArrow(key)) {
            key = cocos2d::enumKeyCodes::KEY_Space;
        }
        EndLevelLayer::keyDown(key, timestamp);
    }

    bool ccTouchBegan(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override {
        return EndLevelLayer::ccTouchBegan(touch, event);
    }

    void ccTouchEnded(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override {
        EndLevelLayer::ccTouchEnded(touch, event);
    }
};
