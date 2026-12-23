/**
 * @file stream.h
 * @brief Messages between a game and a computer over the USB cable.
 *
 * QUICK START
 *
 *   A DualSlide plugged into a computer is a USB drive and, beside it, a
 *   stream: a two-way channel a web page (WebUSB) or a program (libusb) can
 *   open. A game opens the stream, then sends and receives messages. Each
 *   message is a type (STREAM_FIRST_APP_TYPE to 255, the game's own choice)
 *   and up to STREAM_MESSAGE_MAX_SIZE bytes, which arrive whole and in order.
 *
 *       static bool MyGame_Init(void)
 *       {
 *           (void)Stream_Open();
 *           return true;
 *       }
 *
 *       static void MyGame_Update(uint32_t DeltaTimeMilliseconds)
 *       {
 *           uint8_t Type;
 *           uint8_t Message[64];
 *           uint32_t Size;
 *
 *           while(Stream_Receive(&Type, Message, sizeof(Message), &Size))
 *           {
 *               // ... act on the computer's message ...
 *           }
 *
 *           if(Stream_IsHostListening())
 *           {
 *               const uint8_t Score[2] = { Player1, Player2 };
 *               (void)Stream_Send(0x10, Score, sizeof(Score));
 *           }
 *       }
 *
 *   The stream closes by itself when the game stops. While a game has it
 *   open, the computer can see the game's identifier and name, so a web
 *   page knows what it is talking to.
 *
 *   Nothing is stored up for a computer that is not listening: Stream_Send()
 *   returns false until one is. Messages from the computer that arrive while
 *   no game has the stream open are dropped.
 *
 * The wire protocol, for writing the computer's side, is in
 * docs/web-integration.md.
 */

#ifndef STREAM_H
#define STREAM_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Largest message, in bytes, either way. */
#define STREAM_MESSAGE_MAX_SIZE             (1024U)

/** Lowest message type a game may use; lower types belong to the firmware. */
#define STREAM_FIRST_APP_TYPE               (0x10U)

/**
 * @brief Open the stream for the running game.
 *
 * Drops any messages left from before. The computer receives a HELLO
 * message naming the game as soon as it listens.
 *
 * @return true when open; false outside a running game.
 */
bool Stream_Open(void);

/**
 * @brief Close the stream. The computer receives a GOODBYE message.
 */
void Stream_Close(void);

/**
 * @brief Return whether a computer has the stream open and is reading it.
 */
bool Stream_IsHostListening(void);

/**
 * @brief Send a message to the computer.
 *
 * The message is copied, so Data may be reused at once.
 *
 * @param Type Message type, STREAM_FIRST_APP_TYPE to 255.
 * @param Data The message; may be NULL when Size is 0.
 * @param Size Bytes, at most STREAM_MESSAGE_MAX_SIZE.
 *
 * @return true when queued; false when the stream is closed, no computer is
 *         listening, or there is no room yet (see Stream_GetSendSpace()).
 */
bool Stream_Send(uint8_t Type, const void *Data, uint32_t Size);

/**
 * @brief Take the next message from the computer.
 *
 * @param Type     Receives the message type.
 * @param Data     Receives up to Capacity bytes of the message; the rest of
 *                 a longer message is dropped.
 * @param Capacity Bytes Data can hold.
 * @param Size     Receives the message's full size, which may exceed Capacity.
 *
 * @return true when a message was taken; false when none is waiting.
 */
bool Stream_Receive(uint8_t *Type, void *Data, uint32_t Capacity, uint32_t *Size);

/**
 * @brief Return the largest message Stream_Send() would take now, or 0.
 */
uint32_t Stream_GetSendSpace(void);

#ifdef __cplusplus
}
#endif

#endif /* STREAM_H */
