#include <Arduino.h>
#include "I2SSampler.h"
#include "AudioProcessor.h"
#include "NeuralNetwork.h"
#include "RingBuffer.h"
#include "IndicatorLight.h"
#include "DetectWakeWordState.h"

#define WINDOW_SIZE 320
#define STEP_SIZE 160
#define POOLING_SIZE 6
#define AUDIO_LENGTH 16000

constexpr float WAKEWORD_THRESHOLD = 0.50f;
constexpr int REQUIRED_CONSECUTIVE_FRAMES = 2;
constexpr unsigned long LED_FAILSAFE_MS = 2000;
constexpr int IGNORE_FRAMES_AFTER_LED_OFF = 4;

namespace
{
    bool s_led_on_hold = false;
    unsigned long s_led_on_at_ms = 0;
    int s_consecutive_over_threshold = 0;
    int s_ignore_frames_after_off = 0;
}

DetectWakeWordState::DetectWakeWordState(I2SSampler *sample_provider, IndicatorLight *indicator_light)
{
    // save the sample provider for use later
    m_sample_provider = sample_provider;
    m_indicator_light = indicator_light;
    // some stats on performance
    m_average_detect_time = 0;
    m_number_of_runs = 0;
    m_nn = NULL;
    m_audio_processor = NULL;
}
void DetectWakeWordState::enterState()
{
    m_indicator_light->setState(OFF);
    s_led_on_hold = false;
    s_led_on_at_ms = 0;
    s_consecutive_over_threshold = 0;
    s_ignore_frames_after_off = 0;

    // create our audio processor
    m_audio_processor = new AudioProcessor(AUDIO_LENGTH, WINDOW_SIZE, STEP_SIZE, POOLING_SIZE);
    Serial.println("Created audio processor");

    // recreate the neural network only while this state is active
    // so the tensor arena can be released before HTTPS/TLS is started
    m_nn = new NeuralNetwork();
    Serial.println("Created Neural Net");

    m_number_of_detections = 0;
}
bool DetectWakeWordState::run()
{
    if (!m_nn || !m_audio_processor)
    {
        return false;
    }

    if (s_led_on_hold && (millis() - s_led_on_at_ms >= LED_FAILSAFE_MS))
    {
        m_indicator_light->setState(OFF);
        s_led_on_hold = false;
        s_led_on_at_ms = 0;
        s_consecutive_over_threshold = 0;
        s_ignore_frames_after_off = IGNORE_FRAMES_AFTER_LED_OFF;
        m_number_of_detections = 0;
        return false;
    }

    if (s_ignore_frames_after_off > 0)
    {
        // RingBufferAccessor has no explicit clear API here, so we temporarily
        // ignore a few inference frames after LED off to reduce self-feedback retriggers.
        s_ignore_frames_after_off--;
        s_consecutive_over_threshold = 0;
        return false;
    }

    // get access to the samples that have been read in
    RingBufferAccessor *reader = m_sample_provider->getRingBufferReader();
    // rewind by 1 second
    reader->rewind(16000);
    // get hold of the input buffer for the neural network so we can feed it data
    float *input_buffer = m_nn->getInputBuffer();
    // process the samples to get the spectrogram
    m_audio_processor->get_spectrogram(reader, input_buffer);
    // finished with the sample reader
    delete reader;
    // get the prediction for the spectrogram
    float output = m_nn->predict();
    Serial.printf("[AI Score]: %.2f\n", output);

    if (output > WAKEWORD_THRESHOLD)
    {
        s_consecutive_over_threshold++;
    }
    else
    {
        s_consecutive_over_threshold = 0;
    }

    if (!s_led_on_hold && s_consecutive_over_threshold >= REQUIRED_CONSECUTIVE_FRAMES)
    {
        m_indicator_light->setState(ON);
        s_led_on_hold = true;
        s_led_on_at_ms = millis();
        s_consecutive_over_threshold = 0;
        m_number_of_detections++;

        // detected the wake word, stay in DetectWakeWordState for offline testing
        Serial.printf("P(%.2f): Here I am, brain the size of a planet...\n", output);
    }
    // nothing detected stay in the current state
    return false;
}
void DetectWakeWordState::exitState()
{
    m_indicator_light->setState(OFF);
    s_led_on_hold = false;
    s_led_on_at_ms = 0;
    s_consecutive_over_threshold = 0;
    s_ignore_frames_after_off = 0;
    m_number_of_detections = 0;

    // Release wake-word detection resources to maximize free heap for TLS.
    uint32_t free_ram = esp_get_free_heap_size();
    Serial.printf("Free ram before DetectWakeWord cleanup %d\n", free_ram);

    delete m_audio_processor;
    m_audio_processor = NULL;

    delete m_nn;
    m_nn = NULL;

    free_ram = esp_get_free_heap_size();
    Serial.printf("Free ram after DetectWakeWord cleanup %d\n", free_ram);
}
