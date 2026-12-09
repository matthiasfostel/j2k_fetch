# j2k-fetch

Fetch a JPEG 2000 image at a discard level over HTTP Range requests, reading
only the bytes that level needs, and transcode it to HTJ2K.

```python
import j2k_fetch
image = j2k_fetch.fetch("http://cdn.example/texture?id=...", discard=2)
open("out.j2c", "wb").write(image.data)
print(image.width, image.height, image.progression, image.bytes_read, image.requests)
```

The calls release the GIL, so threads fetch several images at once;
`fetch_async` is for asyncio. See https://github.com/matthiasfostel/j2k_fetch.
