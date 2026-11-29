/* asset.h -- Android AAssetManager API over the extracted assets/ folder
 *
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE.
 */
#ifndef STT_ASSET_H
#define STT_ASSET_H
void asset_set_root(const char *assets_dir);
const char *asset_root(void);
#endif
