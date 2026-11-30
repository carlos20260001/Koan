/*
 * Storage for BPrivate::gLooperList, which Messenger.cpp names only on
 * paths the host tests never take. Defined without its class so that
 * LooperList.cpp (and the locking it needs) stays out: a variable's symbol
 * does not depend on its type.
 *
 * Distributed under the terms of the MIT License.
 */

namespace BPrivate {

alignas(16) char gLooperList[256];

}	// namespace BPrivate
