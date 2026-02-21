import json, sys, os
os.environ['PYTHONIOENCODING'] = 'utf-8'
from meaningless import WebExtractor

translation = sys.argv[1]
out_path = sys.argv[2]

books_chapters = {
    "Genesis":50,"Exodus":40,"Leviticus":27,"Numbers":36,"Deuteronomy":34,
    "Joshua":24,"Judges":21,"Ruth":4,"1 Samuel":31,"2 Samuel":24,
    "1 Kings":22,"2 Kings":25,"1 Chronicles":29,"2 Chronicles":36,
    "Ezra":10,"Nehemiah":13,"Esther":10,"Job":42,"Psalms":150,
    "Proverbs":31,"Ecclesiastes":12,"Song of Solomon":8,"Isaiah":66,
    "Jeremiah":52,"Lamentations":5,"Ezekiel":48,"Daniel":12,
    "Hosea":14,"Joel":3,"Amos":9,"Obadiah":1,"Jonah":4,"Micah":7,
    "Nahum":3,"Habakkuk":3,"Zephaniah":3,"Haggai":2,"Zechariah":14,"Malachi":4,
    "Matthew":28,"Mark":16,"Luke":24,"John":21,"Acts":28,"Romans":16,
    "1 Corinthians":16,"2 Corinthians":13,"Galatians":6,"Ephesians":6,
    "Philippians":4,"Colossians":4,"1 Thessalonians":5,"2 Thessalonians":3,
    "1 Timothy":6,"2 Timothy":4,"Titus":3,"Philemon":1,"Hebrews":13,
    "James":5,"1 Peter":5,"2 Peter":3,"1 John":5,"2 John":1,"3 John":1,
    "Jude":1,"Revelation":22
}

extractor = WebExtractor(translation=translation)
verses = []
total = 0

for book, num_chapters in books_chapters.items():
    sys.stdout.write(f"  {book}...")
    sys.stdout.flush()
    book_count = 0
    for ch in range(1, num_chapters + 1):
        try:
            result = extractor.get_chapter(book, ch)
            if isinstance(result, dict):
                for v_str, text in result.items():
                    verses.append({'book': book, 'chapter': ch, 'verse': int(v_str), 'text': str(text).strip()})
                    book_count += 1
            elif isinstance(result, str) and result.strip():
                # Some versions return full chapter as string - split by verse numbers
                # Just store as verse 1 for now
                verses.append({'book': book, 'chapter': ch, 'verse': 1, 'text': result.strip()})
                book_count += 1
        except Exception as e:
            pass
    total += book_count
    sys.stdout.write(f" {book_count}\n")
    sys.stdout.flush()

out = {'translation': translation, 'verses': verses}
with open(out_path, 'w', encoding='utf-8') as f:
    json.dump(out, f, ensure_ascii=False)

print(f'\nTotal: {total} verses from {translation} -> {out_path}')
