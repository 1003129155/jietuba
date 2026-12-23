#include "translation/mac_speech.h"
#import <AVFoundation/AVFoundation.h>

// Keeps track of the utterance being read; callbacks arrive on the main thread.
@interface JietubaSpeechDelegate : NSObject <AVSpeechSynthesizerDelegate>
@property(nonatomic, strong) AVSpeechUtterance *current;
@property(nonatomic) BOOL done;
// The character last announced, or -1 before the first announcement.
@property(nonatomic) NSInteger position;
@end

@implementation JietubaSpeechDelegate
- (void)speechSynthesizer:(AVSpeechSynthesizer *)synthesizer didFinishSpeechUtterance:(AVSpeechUtterance *)utterance {
    if (utterance == self.current) self.done = YES;
}
- (void)speechSynthesizer:(AVSpeechSynthesizer *)synthesizer didCancelSpeechUtterance:(AVSpeechUtterance *)utterance {
    if (utterance == self.current) self.done = YES;
}
- (void)speechSynthesizer:(AVSpeechSynthesizer *)synthesizer
    willSpeakRangeOfSpeechString:(NSRange)range
                       utterance:(AVSpeechUtterance *)utterance {
    if (utterance == self.current) self.position = static_cast<NSInteger>(range.location);
}
@end

namespace jietuba::mac {
std::vector<VoiceInfo> speech_voices() {
    std::vector<SystemVoice> found;
    @autoreleasepool {
        NSMutableDictionary<NSString *, NSString *> *defaults = [NSMutableDictionary dictionary];
        for (AVSpeechSynthesisVoice *voice in AVSpeechSynthesisVoice.speechVoices) {
            NSString *language = voice.language;
            if (!defaults[language]) defaults[language] = [AVSpeechSynthesisVoice voiceWithLanguage:language].identifier ?: @"";
            found.push_back({QString::fromNSString(voice.name), QString::fromNSString(language), QString::fromNSString(voice.identifier),
                             static_cast<int>(voice.quality), (voice.voiceTraits & AVSpeechSynthesisVoiceTraitIsNoveltyVoice) != 0,
                             [voice.identifier isEqualToString:defaults[language]] == YES});
        }
    }
    return rank_system_voices(std::move(found));
}

namespace {
class Backend : public SpeechBackend {
public:
    Backend() : delegate_([JietubaSpeechDelegate new]) {}
    ~Backend() override { silence(); }

    bool voices(std::vector<VoiceInfo> &found, QString &) override {
        found = speech_voices();
        return true;
    }

    bool speak(const VoiceInfo &voice, const QString &text, const SpeechStyle &style, QString &error) override {
        @autoreleasepool {
            AVSpeechSynthesisVoice *chosen = [AVSpeechSynthesisVoice voiceWithIdentifier:voice.token.toNSString()];
            if (!chosen) {
                error = "voice unavailable: " + voice.token;
                return false;
            }
            silence();
            // A synthesizer that was stopped may drop what it is given next, so every reading has its own.
            synthesizer_ = [AVSpeechSynthesizer new];
            synthesizer_.delegate = delegate_;
            AVSpeechUtterance *utterance = [AVSpeechUtterance speechUtteranceWithString:text.toNSString()];
            utterance.voice = chosen;
            utterance.rate = av_speech_rate(style.rate);
            utterance.volume = std::clamp(style.volume, 0, 100) / 100.0f;
            delegate_.current = utterance;
            delegate_.done = NO;
            delegate_.position = -1;
            polls_ = 0;
            [synthesizer_ speakUtterance:utterance];
            return true;
        }
    }

    bool purge(QString &) override {
        silence();
        return true;
    }

    bool poll(SpeechStatus &status, QString &) override {
        // A voice that announces no words still has to look alive.
        const qint64 position = delegate_.position >= 0 ? delegate_.position : ++polls_;
        status = {!synthesizer_ || delegate_.done, position, 0};
        return true;
    }

    bool close(QString &) override {
        silence();
        return true;
    }

private:
    void silence() {
        @autoreleasepool {
            delegate_.current = nil;
            [synthesizer_ stopSpeakingAtBoundary:AVSpeechBoundaryImmediate];
            synthesizer_ = nil;
        }
    }
    JietubaSpeechDelegate *delegate_;
    AVSpeechSynthesizer *synthesizer_ = nil;
    qint64 polls_ = 0;
};
}

std::shared_ptr<SpeechBackend> create_speech_backend() { return std::make_shared<Backend>(); }
}
