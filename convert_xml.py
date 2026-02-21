import xml.etree.ElementTree as ET
import json, sys

xml_path = sys.argv[1]
translation = sys.argv[2]
out_path = sys.argv[3]

tree = ET.parse(xml_path)
root = tree.getroot()

verses = []
for book in root.findall('b'):
    book_name = book.get('n')
    for chapter in book.findall('c'):
        ch_num = int(chapter.get('n'))
        for verse in chapter.findall('v'):
            v_num = int(verse.get('n'))
            text = verse.text or ''
            verses.append({
                'book': book_name,
                'chapter': ch_num,
                'verse': v_num,
                'text': text.strip()
            })

out = {'translation': translation, 'verses': verses}
with open(out_path, 'w', encoding='utf-8') as f:
    json.dump(out, f, ensure_ascii=False)

print(f'Converted {len(verses)} verses from {translation}')
