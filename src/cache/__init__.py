from .zip_zip_tree import ZipZipTreeCache, ZipZipTreeRLCache
from .lru_k import LRUKCache
from .arc import ARCCache
from .wtinylfu import WTinyLFUCache
from .buffer_pool import BufferPoolManager, PageIO, SimulatedDisk, build_pool

POLICY_MAP = {
    "zip_zip_tree":    ZipZipTreeCache,
    "zip_zip_tree_rl": ZipZipTreeRLCache,
    "lru_k":           LRUKCache,
    "arc":             ARCCache,
    "wtinylfu":        WTinyLFUCache,
}
