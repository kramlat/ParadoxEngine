#include "LevelEditor.h"
#include "TerrainEditor.h"

#include "GameInterface.h"
#include "../../DebugPeek.h"
#include "../../EditorLive.h"
extern "C" {
#include "../../EditorTerrain.h"
}

#include <cstdio>
#include <cstring>
#include <cstdlib>

#include <QApplication>
#include <QCloseEvent>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QGuiApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace LevelEditor {

namespace {

// (the first five columns of the objects' table edit as text, the last three are check boxes)
enum ObjectColumn { ColX, ColY, ColId, ColName, ColSubtype, ColXFlip, ColYFlip, ColRemember, ObjectColumnCount };
enum RingColumn { RingColX, RingColY, RingColCount, RingColVertical, RingColumnCount };
constexpr int kPickRadius = 12;
constexpr int kUnderCursor = 6; // (the pad's B erases what is under the cursor: an object or a ring right at it, and nothing when there is none)

struct Window {
	QDialog *dialog = nullptr;
	QLabel *level_label = nullptr, *message = nullptr, *folder_label = nullptr;
	QPushButton *edit_button = nullptr, *playtest_button = nullptr;
	QMainWindow *main = nullptr;
	QTableWidget *objects = nullptr, *rings = nullptr;
	QTabWidget *tabs = nullptr;
	QLineEdit *filter = nullptr;
	QListWidget *id_list = nullptr;
	QSpinBox *subtype = nullptr, *ring_count = nullptr;
	QCheckBox *x_flip = nullptr, *y_flip = nullptr, *remember = nullptr, *vertical = nullptr;
	QRadioButton *place_objects = nullptr, *place_rings = nullptr;
	bool filling = false; // the tables are being rebuilt: their edits are not the user's
	int shown_zone = -1, shown_act = -1;
	bool shown_in_level = false;
	int drag_object = -1, drag_ring = -1;
	int drag_dx = 0, drag_dy = 0;
	bool moved = false;
	int pointer_x = -1, pointer_y = -1; // where the pointer is in the picture (-1: not over it)
} w;

QString HexText(int value, int digits) {
	return QString("%1").arg(value, digits, 16, QChar('0')).toUpper();
}

int ParseHex(const QString &text, bool *ok) {
	return text.trimmed().remove("0x", Qt::CaseInsensitive).remove('$').toInt(ok, 16);
}

QString OutputFolder() {
	QSettings settings("ParadoxEngine", game_info.app_id);
	QString dir = settings.value("editor/output").toString();
	if (dir.isEmpty())
		dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/editor-out";
	return dir;
}

QString ObjectLabel(int id) {
	const char *name = Peek_ObjectName(id);
	return name ? QString::fromUtf8(name) : QString();
}

// What a subtype is called: the game's own name for it (a monitor's icon), else "generic" for a plain 0
QString SubtypeLabel(int id, int subtype) {
	if (const char *name = Peek_SubtypeName(id, subtype))
		return QString::fromLatin1(name);
	return subtype == 0 ? QString("generic") : QString();
}
QString SubtypeText(int id, int subtype) { // "sub $04 Rings"
	const QString name = SubtypeLabel(id, subtype);
	return name.isEmpty() ? QString("sub $%1").arg(HexText(subtype, 2)) : QString("sub $%1 %2").arg(HexText(subtype, 2), name);
}

QString LevelTitle(const EditorPeek &peek) {
	QString zone = QString("Zone $%1").arg(HexText(peek.zone, 2));
	if (game_zone_list != nullptr)
		for (int i = 0; i < game_zone_list->count; i++)
			if (game_zone_list->zones[i].id == peek.zone)
				zone = QString::fromUtf8(game_zone_list->zones[i].name);
	return QString("%1, act %2").arg(zone).arg(peek.act + 1);
}

void SetMessage(const QString &text) {
	if (getenv("SONIC_QT_EDITOR"))
		fprintf(stderr, "LEVELEDITOR: %s\n", text.toUtf8().constData());
	if (w.message)
		w.message->setText(text);
}

void RebuildTables() {
	w.filling = true;
	const EditorLevel &level = editor_session.level;
	w.objects->setRowCount(editor_open ? level.object_count : 0);
	for (int i = 0; editor_open && i < level.object_count; i++) {
		const EditorObject &o = level.objects[i];
		auto text = [&](int col, const QString &value, bool editable) {
			auto *item = new QTableWidgetItem(value);
			if (!editable)
				item->setFlags(item->flags() & ~Qt::ItemIsEditable);
			w.objects->setItem(i, col, item);
		};
		text(ColX, HexText(o.x, 4), true);
		text(ColY, HexText(o.y, 3), true);
		text(ColId, HexText(o.id, 2), true);
		text(ColName, ObjectLabel(o.id), false);
		text(ColSubtype, HexText(o.subtype, 2), true);
		const bool flags[3] = { o.x_flip, o.y_flip, o.remember };
		for (int c = 0; c < 3; c++) {
			auto *item = new QTableWidgetItem();
			item->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
			item->setCheckState(flags[c] ? Qt::Checked : Qt::Unchecked);
			w.objects->setItem(i, ColXFlip + c, item);
		}
	}
	w.rings->setRowCount(editor_open ? level.ring_count : 0);
	for (int i = 0; editor_open && i < level.ring_count; i++) {
		const EditorRing &r = level.rings[i];
		w.rings->setItem(i, RingColX, new QTableWidgetItem(HexText(r.x, 4)));
		w.rings->setItem(i, RingColY, new QTableWidgetItem(HexText(r.y, 3)));
		w.rings->setItem(i, RingColCount, new QTableWidgetItem(QString::number(r.count)));
		auto *item = new QTableWidgetItem();
		item->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
		item->setCheckState(r.vertical ? Qt::Checked : Qt::Unchecked);
		w.rings->setItem(i, RingColVertical, item);
	}
	w.filling = false;
}

void Changed(const QString &what) { // the model changed: the game loads the level's objects again from it
	Editor_Apply();
	RebuildTables();
	SetMessage(what);
}

void ObjectEdited(int row, int column) {
	if (w.filling || !editor_open || row >= editor_session.level.object_count)
		return;
	EditorObject o = editor_session.level.objects[row];
	bool ok = true;
	switch (column) {
		case ColX: o.x = (uint16_t)ParseHex(w.objects->item(row, column)->text(), &ok); break;
		case ColY: o.y = (uint16_t)(ParseHex(w.objects->item(row, column)->text(), &ok) & 0xFFF); break;
		case ColId: o.id = (uint8_t)ParseHex(w.objects->item(row, column)->text(), &ok); break;
		case ColSubtype: o.subtype = (uint8_t)ParseHex(w.objects->item(row, column)->text(), &ok); break;
		case ColXFlip: o.x_flip = w.objects->item(row, column)->checkState() == Qt::Checked; break;
		case ColYFlip: o.y_flip = w.objects->item(row, column)->checkState() == Qt::Checked; break;
		case ColRemember: o.remember = w.objects->item(row, column)->checkState() == Qt::Checked; break;
		default: return;
	}
	if (!ok) {
		RebuildTables(); // (not a number: back to what it was)
		return;
	}
	EditorLevel_SetObject(&editor_session.level, row, &o);
	Changed("Object changed.");
}

void RingEdited(int row, int column) {
	if (w.filling || !editor_open || row >= editor_session.level.ring_count)
		return;
	EditorRing r = editor_session.level.rings[row];
	bool ok = true;
	switch (column) {
		case RingColX: r.x = (uint16_t)ParseHex(w.rings->item(row, column)->text(), &ok); break;
		case RingColY: r.y = (uint16_t)(ParseHex(w.rings->item(row, column)->text(), &ok) & 0xFFF); break;
		case RingColCount: r.count = (uint8_t)qBound(1, w.rings->item(row, column)->text().toInt(&ok), 8); break;
		case RingColVertical: r.vertical = w.rings->item(row, column)->checkState() == Qt::Checked; break;
		default: return;
	}
	if (!ok) {
		RebuildTables();
		return;
	}
	EditorLevel_SetRing(&editor_session.level, row, &r);
	Changed("Ring changed.");
}

int PickedId() {
	QListWidgetItem *item = w.id_list->currentItem();
	return item ? item->data(Qt::UserRole).toInt() : 0;
}

void FilterIds() {
	const QString needle = w.filter->text().trimmed().toLower();
	for (int i = 0; i < w.id_list->count(); i++) {
		QListWidgetItem *item = w.id_list->item(i);
		item->setHidden(!needle.isEmpty() && !item->text().toLower().contains(needle));
	}
}

void StartEditing() {
	EditorPeek peek;
	Peek_EditorState(&peek);
	if (!peek.in_level) {
		SetMessage("Start a level first: the editor works on the level that is running.");
		return;
	}
	Editor_Open(peek.zone, peek.act, peek.objects, peek.rings);
	Editor_SetCursor(peek.player_x, peek.player_y); // (the cursor starts where the player was)
	TerrainEditor::Reset();
	Editor_Apply();
	RebuildTables();
	SetMessage("Editing. Left click places, drag moves, right click deletes. Gamepad: A places, B erases what is under the cursor, X and Y change the object, right stick the subtype, LT flips it upside down, RT turns it, Select switches between objects and rings.");
}

// Closes the editor: asks about what was not saved, hands the level back to the game's own data (Editor_Close) and starts the game over at the Sega screen. False when the user cancels.
bool CloseEditor();
void StopEditing() {
	CloseEditor();
}

// The files of the level being edited, in the output folder: <folder>/slotNN/<S2Objects>/<SSZ1> (as they are in res/), or objects_aN.bin when the game gives no names
bool Save() {
	if (!editor_open)
		return false;
	const bool keymaker_level = Editor_HasTarget(); // (a zone of the Keymaker's: named by its own zone number and code)
	const int save_zone = keymaker_level ? Editor_TargetZone() : editor_session.zone, save_act = keymaker_level ? Editor_TargetAct() : editor_session.act;
	const QString slot = QString("%1/slot%2").arg(OutputFolder(), HexText(save_zone, 2));
	const QByteArray keymaker_name = QString("%1%2").arg(Editor_TargetCode()).arg(save_act + 1).toLatin1();
	const char *level_name = keymaker_level ? keymaker_name.constData() : Peek_LevelName(editor_session.zone, editor_session.act);
	auto path = [&](const char *folder, const char *fallback) {
		if (folder != nullptr && level_name != nullptr)
			return QString("%1/%2/%3").arg(slot, folder, level_name);
		return QString("%1/%2_act%3.bin").arg(slot, fallback).arg(editor_session.act + 1);
	};
	static uint8_t buffer[EDITOR_MAX_OBJECTS * 6 + 6];
	bool ok = true;
	struct Kind { QString path; size_t size; };
	Kind kinds[2];
	kinds[0] = { path(Peek_LevelObjectsFolder(), "objects"), EditorLevel_WriteObjects(&editor_session.level, buffer, sizeof(buffer)) };
	QByteArray objects(reinterpret_cast<const char *>(buffer), (qsizetype)kinds[0].size);
	static uint8_t ring_buffer[EDITOR_MAX_RINGS * 4 + 4];
	kinds[1] = { path(Peek_LevelRingsFolder(), "rings"), EditorLevel_WriteRings(&editor_session.level, ring_buffer, sizeof(ring_buffer)) };
	QByteArray rings(reinterpret_cast<const char *>(ring_buffer), (qsizetype)kinds[1].size);
	const QByteArray *data[2] = { &objects, &rings };
	for (int i = 0; i < 2; i++) {
		QDir().mkpath(QFileInfo(kinds[i].path).absolutePath());
		QFile file(kinds[i].path);
		ok = ok && file.open(QIODevice::WriteOnly) && file.write(*data[i]) == data[i]->size();
	}
	QString terrain_message;
	ok = TerrainEditor::Save(slot, save_zone, save_act, &terrain_message) && ok;
	if (ok) {
		editor_session.level.dirty = false;
		SetMessage(QString("Saved to %1 (copy its files into res/ to keep them).").arg(slot));
	} else {
		SetMessage("Could not save: check the output folder.");
	}
	if (EditorLevel_RememberCount(&editor_session.level) > 255)
		SetMessage(w.message->text() + " More than 255 objects remember their state: the extra ones will not.");
	return ok;
}

bool CloseEditor() {
	if (!editor_open)
		return true;
	if (editor_session.level.dirty || TerrainEditor::Dirty()) {
		const auto answer = QMessageBox::question(w.dialog, "Level Editor", "The changes have not been saved.", QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
		if (answer == QMessageBox::Cancel)
			return false;
		if (answer == QMessageBox::Save && !Save())
			return false;
	}
	Editor_Close(); // (the level's own data is used from here on)
	TerrainEditor::Reset();
	RebuildTables();
	SetMessage("Not editing.");
	return true;
}

// The editor's window: closing it closes the editor
class EditorDialog : public QDialog {
public:
	using QDialog::QDialog;

public:
	void reject() override { close(); } // (Esc closes it like the window's button)

protected:
	void closeEvent(QCloseEvent *e) override {
		if (CloseEditor())
			QDialog::closeEvent(e);
		else
			e->ignore();
	}
};

void Build(QMainWindow *parent) {
	w.dialog = new EditorDialog(parent, Qt::Tool);
	w.main = parent;
	w.dialog->setWindowTitle("Level Editor");
	w.dialog->resize(600, 760); // (half as wide as the tools' own sizes want: the tabs scroll)
	auto *outer = new QVBoxLayout(w.dialog);

	w.level_label = new QLabel(w.dialog);
	outer->addWidget(w.level_label);
	w.edit_button = new QPushButton("Editing: off", w.dialog);
	w.edit_button->setCheckable(true); // (one switch: on takes the level, off gives it back to play)
	outer->addWidget(w.edit_button);
	// Playtest: Sonic (and Tails) are in the level again, where the cursor is, and the level is played as edited; again to go back to editing
	w.playtest_button = new QPushButton("Playtest (show Sonic)", w.dialog);
	w.playtest_button->setCheckable(true);
	w.playtest_button->setEnabled(false);
	outer->addWidget(w.playtest_button);
	QObject::connect(w.playtest_button, &QPushButton::toggled, w.dialog, [](bool on) {
		Editor_SetPlaytest(on);
		SetMessage(on ? "Playtest: the level is playable as edited. Press again to go back to editing." : "Editing.");
		if (on && w.main != nullptr) { // (the keys go to the game)
			w.main->activateWindow();
			w.main->centralWidget()->setFocus();
		}
	});
	QObject::connect(w.edit_button, &QPushButton::clicked, w.dialog, [](bool on) {
		if (on)
			StartEditing();
		else
			StopEditing(); // (back to play from the level's own data: asks about changes that were not saved)
	});

	// One window: the placement of objects and rings, and the terrain tools, as tabs
	auto *main_tabs = new QTabWidget(w.dialog);
	outer->addWidget(main_tabs, 1);
	auto *place_page = new QWidget();
	auto *layout = new QVBoxLayout(place_page);
	main_tabs->addTab(place_page, "Objects and rings");
	auto *tabs = w.tabs = new QTabWidget(place_page);
	layout->addWidget(tabs, 3);
	w.objects = new QTableWidget(0, ObjectColumnCount, tabs);
	w.objects->setHorizontalHeaderLabels({ "X", "Y", "Id", "Object", "Subtype", "X flip", "Y flip", "Remember" });
	w.objects->horizontalHeader()->setStretchLastSection(true);
	w.objects->setSelectionBehavior(QAbstractItemView::SelectRows);
	QObject::connect(w.objects, &QTableWidget::cellChanged, w.dialog, ObjectEdited);
	tabs->addTab(w.objects, "Objects");
	w.rings = new QTableWidget(0, RingColumnCount, tabs);
	w.rings->setHorizontalHeaderLabels({ "X", "Y", "Rings", "Vertical" });
	w.rings->horizontalHeader()->setStretchLastSection(true);
	w.rings->setSelectionBehavior(QAbstractItemView::SelectRows);
	QObject::connect(w.rings, &QTableWidget::cellChanged, w.dialog, RingEdited);
	tabs->addTab(w.rings, "Rings");
	// Selecting an entry takes the cursor there (the players are not in the level while it is edited: the cursor is, and the camera follows it)
	QObject::connect(w.objects, &QTableWidget::itemSelectionChanged, w.dialog, [] {
		const int row = w.objects->currentRow();
		if (!w.filling && editor_open && row >= 0 && row < editor_session.level.object_count)
			Editor_SetCursor(editor_session.level.objects[row].x, editor_session.level.objects[row].y);
	});
	QObject::connect(w.rings, &QTableWidget::itemSelectionChanged, w.dialog, [] {
		const int row = w.rings->currentRow();
		if (!w.filling && editor_open && row >= 0 && row < editor_session.level.ring_count)
			Editor_SetCursor(editor_session.level.rings[row].x, editor_session.level.rings[row].y);
	});
	QObject::connect(tabs, &QTabWidget::currentChanged, w.dialog, [](int index) { // (and the tab says what the clicks place)
		w.place_objects->setChecked(index == 0);
		w.place_rings->setChecked(index == 1);
	});

	auto *remove_row = new QHBoxLayout();
	auto *remove = new QPushButton("Delete selected", w.dialog);
	remove_row->addWidget(remove);
	remove_row->addStretch();
	layout->addLayout(remove_row);
	QObject::connect(remove, &QPushButton::clicked, w.dialog, [tabs] {
		if (!editor_open)
			return;
		QTableWidget *table = tabs->currentIndex() == 0 ? w.objects : w.rings;
		const int row = table->currentRow();
		if (row < 0)
			return;
		if (tabs->currentIndex() == 0)
			EditorLevel_RemoveObject(&editor_session.level, row);
		else
			EditorLevel_RemoveRing(&editor_session.level, row);
		Changed("Deleted.");
	});

	// What a click places
	auto *place_row = new QHBoxLayout();
	w.place_objects = new QRadioButton("Place objects", w.dialog);
	w.place_objects->setChecked(true);
	auto *place_rings = w.place_rings = new QRadioButton("Place rings", w.dialog);
	place_row->addWidget(w.place_objects);
	place_row->addWidget(place_rings);
	place_row->addStretch();
	layout->addLayout(place_row);

	w.filter = new QLineEdit(w.dialog);
	w.filter->setPlaceholderText("Find an object by name or id");
	layout->addWidget(w.filter);
	QObject::connect(w.filter, &QLineEdit::textChanged, w.dialog, [](const QString &) { FilterIds(); });
	w.id_list = new QListWidget(w.dialog);
	for (int id = 3; id < 0x100; id++) { // (ids 1 and 2 are the players, which the game makes itself)
		const QString name = ObjectLabel(id);
		auto *item = new QListWidgetItem(QString("%1  %2").arg(HexText(id, 2), name.isEmpty() ? QString("(unnamed)") : name), w.id_list);
		item->setData(Qt::UserRole, id);
		if (name.isEmpty())
			item->setForeground(Qt::gray);
	}
	w.id_list->setCurrentRow(0x26 - 3); // (a monitor, which every game has: a harmless first choice)
	layout->addWidget(w.id_list, 2);

	auto *options = new QHBoxLayout();
	w.subtype = new QSpinBox(w.dialog);
	w.subtype->setRange(0, 255);
	w.subtype->setDisplayIntegerBase(16);
	w.subtype->setPrefix("Subtype $");
	w.x_flip = new QCheckBox("X flip", w.dialog);
	w.y_flip = new QCheckBox("Y flip", w.dialog);
	w.remember = new QCheckBox("Remember", w.dialog);
	w.ring_count = new QSpinBox(w.dialog);
	w.ring_count->setRange(1, 8);
	w.ring_count->setPrefix("Rings ");
	w.ring_count->setValue(5);
	w.vertical = new QCheckBox("Vertical", w.dialog);
	for (QWidget *widget : std::initializer_list<QWidget *>{ w.subtype, w.x_flip, w.y_flip, w.remember, w.ring_count, w.vertical })
		options->addWidget(widget);
	layout->addLayout(options);

	TerrainEditor::AddTabs(main_tabs);
	QObject::connect(main_tabs, &QTabWidget::currentChanged, w.dialog, [](int) { TerrainEditor::Refresh(); });

	auto *save_row = new QHBoxLayout();
	auto *save = new QPushButton("Save", w.dialog);
	auto *choose = new QPushButton("Output folder...", w.dialog);
	auto *open = new QPushButton("Open folder", w.dialog);
	save_row->addWidget(save);
	save_row->addWidget(choose);
	save_row->addWidget(open);
	outer->addLayout(save_row);
	w.folder_label = new QLabel(w.dialog);
	w.folder_label->setWordWrap(true);
	outer->addWidget(w.folder_label);
	w.message = new QLabel("Not editing.", w.dialog);
	w.message->setWordWrap(true);
	outer->addWidget(w.message);
	w.folder_label->setText("Saves go to: " + OutputFolder());

	QObject::connect(save, &QPushButton::clicked, w.dialog, [] { Save(); });
	QObject::connect(choose, &QPushButton::clicked, w.dialog, [] {
		const QString dir = QFileDialog::getExistingDirectory(w.dialog, "Level editor output folder", OutputFolder());
		if (dir.isEmpty())
			return;
		QSettings("ParadoxEngine", game_info.app_id).setValue("editor/output", dir);
		w.folder_label->setText("Saves go to: " + dir);
	});
	QObject::connect(open, &QPushButton::clicked, w.dialog, [] {
		QDir().mkpath(OutputFolder());
		QDesktopServices::openUrl(QUrl::fromLocalFile(OutputFolder()));
	});
}

EditorObject NewObject(int x, int y) {
	EditorObject o = {};
	o.x = (uint16_t)qMax(0, x);
	o.y = (uint16_t)qBound(0, y, 0xFFF);
	o.id = (uint8_t)PickedId();
	o.subtype = (uint8_t)w.subtype->value();
	o.x_flip = w.x_flip->isChecked();
	o.y_flip = w.y_flip->isChecked();
	o.remember = w.remember->isChecked();
	return o;
}

} // namespace


// ---- Keymaker mode: a level made from nothing, in any zone that is empty, even one past the end of the game's zone array ----
// The game keeps running the level the editor was opened in (the game's tables have no such zone); what the zone number and the code you give only do is name the files the editor saves and the C code it copies,
// so that the zone can be added to the tables. The terrain is a blank one with a floor (or another zone's, loaded from it), the objects and rings none.
namespace {
QDialog *keymaker = nullptr;
struct KeymakerWidgets {
	QSpinBox *zone;
	QComboBox *act, *start;
	QLineEdit *code;
	QLabel *info;
} km;

QString ZoneStatus(int zone, int act) {
	EditorPeek peek;
	Peek_EditorState(&peek);
	if (zone >= peek.zone_count)
		return QString("Zone $%1 is outside the game's zone array (it has %2 zones): the tables need to grow to hold it. The files and the C code are made all the same.").arg(zone, 2, 16, QChar('0')).arg(peek.zone_count).toUpper();
	if (Game_EditorZoneHasTerrain(zone, act)) {
		const char *name = Peek_ZoneName(zone);
		return QString("Zone $%1 has a level already (%2): its files would be written over if you copy them into res/.").arg(zone, 2, 16, QChar('0')).arg(name ? name : "no name").toUpper();
	}
	return QString("Zone $%1 is an empty slot of the array.").arg(zone, 2, 16, QChar('0')).toUpper();
}

QString KeymakerCode() {
	QString code;
	for (const QChar c : km.code->text())
		if (c.isLetterOrNumber() && c.unicode() < 128)
			code += c.toUpper();
	return code.left(8);
}

void KeymakerStart() {
	const QString code = KeymakerCode();
	if (code.isEmpty() || code[0].isDigit()) {
		km.info->setText("Give the zone a code first: letters and digits, a letter first (WNT for a winter zone).");
		return;
	}
	EditorPeek peek;
	Peek_EditorState(&peek);
	if (!peek.in_level) {
		km.info->setText("Start a level first: the editor works on the level that is running (any will do: its terrain, objects and rings are replaced).");
		return;
	}
	if (getenv("SONIC_QT_KEYMAKER") == nullptr && QMessageBox::question(km.zone, "Keymaker", "This replaces the running level's terrain, objects and rings with a new level's (nothing is saved to the game's own files). Go on?") != QMessageBox::Yes)
		return;
	if (!editor_open)
		StartEditing();
	if (!editor_open)
		return;
	const int zone = km.zone->value(), act = km.act->currentIndex();
	QString message;
	if (km.start->currentIndex() == 0) {
		if (!EditorTerrain_MakeBlank()) {
			km.info->setText("This level has no terrain to start over (it needs its tile, block and chunk buffers).");
			return;
		}
	} else {
		const char *why = Game_EditorImportTerrain(km.start->currentData().toInt(), 0, EDITOR_IMPORT_TILES | EDITOR_IMPORT_BLOCKS | EDITOR_IMPORT_CHUNKS | EDITOR_IMPORT_SOLIDS | EDITOR_IMPORT_PALETTE);
		if (why != nullptr) {
			km.info->setText(QString("Cannot load that zone: %1.").arg(why));
			return;
		}
		size_t bytes;
		uint8_t *layout = Editor_Layout(&bytes);
		memset(layout, 0, bytes); // (an empty layout: the chunks are drawn in)
		EditorLevel_Clear(&editor_session.level);
	}
	Editor_SetTarget(zone, act, code.toLatin1().constData());
	Editor_SetCursor(0x80, 0x100);
	Editor_RedrawLevel();
	Editor_Apply();
	TerrainEditor::StartedNewLevel();
	RebuildTables();
	SetMessage(QString("Keymaker: a new level for zone $%1, act %2, code %3. Save writes it under that name.").arg(zone, 2, 16, QChar('0')).arg(act + 1).arg(code).toUpper());
	km.info->setText("Editing the new level. The Tiles, Blocks and Chunks tabs change its terrain; Objects and rings places what is in it.");
}

void KeymakerCopyCode() {
	const QString code = KeymakerCode();
	if (code.isEmpty() || code[0].isDigit()) {
		km.info->setText("Give the zone a code first.");
		return;
	}
	const auto folder = [](int kind) { const char *f = Peek_TerrainFolder(kind); return QString(f ? f : "Res"); };
	const int zone = km.zone->value();
	QString text;
	text += QString("// %1: a zone made in the level editor's Keymaker mode. Save in the editor first, copy its files into res/ (%2/%1, %3/%1, %4/%1, the palette and the layout), and add them to the project's resources.\n").arg(code, folder(0), folder(1), folder(2));
	text += QString("ZoneId_%1 = 0x%2, // (in the zone list; the tables sized by the zone count grow with it)\n\n").arg(code).arg(QString::number(zone, 16).toUpper());
	text += "// the level load block table (the zone's row, an entry for each of its acts):\n";
	text += QString("[ZoneId_%1] = LLB_ACTS(LLB(0, %2_%1, 0, %3_%1, PalId_%1, %4_%1)),\n").arg(code, folder(0), folder(1), folder(2));
	QGuiApplication::clipboard()->setText(text);
	km.info->setText("The C code is on the clipboard.");
}
} // namespace

void KeymakerForTest(QMainWindow *window, int zone, int act, const QString &code) { // (the automated check's: the dialog's Start button, with these)
	ShowKeymaker(window);
	km.zone->setValue(zone);
	km.act->setCurrentIndex(act);
	km.code->setText(code);
	KeymakerStart();
}

void ShowKeymaker(QMainWindow *window) {
	if (keymaker == nullptr) {
		keymaker = new QDialog(window);
		keymaker->setWindowTitle("Keymaker");
		auto *layout = new QVBoxLayout(keymaker);
		auto *note = new QLabel("Keymaker mode (named for the Matrix Reloaded character who makes a key to any door): pick any zone number that has no level (an empty slot, or one past the end of the game's zone array) and jump straight into editing a new level for it. The game cannot run a zone it does not have, so the level is made in the one that is running; the zone number and the code only name what is saved and copied.", keymaker);
		note->setWordWrap(true);
		layout->addWidget(note);
		auto *row = new QHBoxLayout();
		km.zone = new QSpinBox(keymaker);
		km.zone->setRange(0, 255);
		km.zone->setDisplayIntegerBase(16);
		km.zone->setPrefix("Zone $");
		EditorPeek peek;
		Peek_EditorState(&peek);
		km.zone->setValue(peek.zone_count);
		km.act = new QComboBox(keymaker);
		for (int a = 0; a < 4; a++)
			km.act->addItem(QString("Act %1").arg(a + 1));
		km.code = new QLineEdit(keymaker);
		km.code->setPlaceholderText("Code, e.g. WNT");
		km.code->setMaxLength(8);
		row->addWidget(km.zone);
		row->addWidget(km.act);
		row->addWidget(km.code, 1);
		layout->addLayout(row);
		km.start = new QComboBox(keymaker);
		km.start->addItem("Start from: a blank level with a floor", -1);
		for (int z = 0; z < peek.zone_count; z++)
			if (Game_EditorZoneHasTerrain(z, 0)) {
				const char *name = Peek_ZoneName(z), *code = Peek_ZoneCode(z);
				km.start->addItem(QString("Start from: %1's terrain").arg(name ? name : (code ? code : "a zone")), z);
			}
		layout->addWidget(km.start);
		km.info = new QLabel(keymaker);
		km.info->setWordWrap(true);
		layout->addWidget(km.info);
		auto *buttons = new QHBoxLayout();
		auto *start = new QPushButton("Start editing", keymaker);
		auto *copy = new QPushButton("Copy the C code", keymaker);
		buttons->addWidget(start);
		buttons->addWidget(copy);
		layout->addLayout(buttons);
		const auto refresh = [] { km.info->setText(ZoneStatus(km.zone->value(), km.act->currentIndex())); };
		QObject::connect(km.zone, qOverload<int>(&QSpinBox::valueChanged), keymaker, refresh);
		QObject::connect(km.act, qOverload<int>(&QComboBox::currentIndexChanged), keymaker, refresh);
		QObject::connect(start, &QPushButton::clicked, keymaker, [] { KeymakerStart(); });
		QObject::connect(copy, &QPushButton::clicked, keymaker, [] { KeymakerCopyCode(); });
		refresh();
	}
	keymaker->show();
	keymaker->raise();
}

void Show(QMainWindow *window) {
	if (w.dialog == nullptr)
		Build(window);
	w.dialog->show();
	w.dialog->raise();
	w.dialog->activateWindow();
	if (!editor_open)
		StartEditing();
}

void TogglePlaytest() {
	if (w.playtest_button != nullptr && w.playtest_button->isEnabled())
		w.playtest_button->toggle();
}

bool CloseNow() {
	return CloseEditor();
}

void SelectObjectRow(int row) {
	if (w.objects != nullptr)
		w.objects->selectRow(row);
}

void SelectTab(int index) {
	if (IsOpen())
		w.tabs->setCurrentIndex(index);
}

void PickObject(int id, int subtype) {
	if (!IsOpen())
		return;
	w.filter->clear();
	for (int i = 0; i < w.id_list->count(); i++)
		if (w.id_list->item(i)->data(Qt::UserRole).toInt() == id) {
			w.id_list->setCurrentRow(i);
			break;
		}
	w.subtype->setValue(subtype);
}

bool SaveNow() {
	return Save();
}

void GrabTabs(const QString &prefix) {
	if (w.dialog == nullptr)
		return;
	for (QTabWidget *tabs : w.dialog->findChildren<QTabWidget *>()) {
		for (int t = 0; t < tabs->count(); t++) {
			tabs->setCurrentIndex(t);
			for (int i = 0; i < 5; i++)
				QApplication::processEvents();
			w.dialog->grab().save(QString("%1-tab%2.png").arg(prefix).arg(t));
		}
		tabs->setCurrentIndex(0);
		break;
	}
}

bool IsOpen() {
	return w.dialog != nullptr && w.dialog->isVisible();
}

bool Editing() {
	return editor_present && !editor_playtest;
}

bool Mouse(int kind, int button, int x, int y) {
	if (kind == 3) { // the pointer moved over the picture
		w.pointer_x = x;
		w.pointer_y = y;
		return false;
	}
	if (!Editing())
		return false;
	EditorPeek peek;
	Peek_EditorState(&peek);
	const int wx = peek.camera_x + x, wy = peek.camera_y + y;
	EditorLevel &level = editor_session.level;
	const bool objects = w.place_objects->isChecked();
	if (kind == 0 && button == Qt::LeftButton) {
		// whatever is under the pointer is picked up, whichever is being placed (the one being placed first)
		w.drag_object = EditorLevel_FindObject(&level, wx, wy, kPickRadius);
		w.drag_ring = EditorLevel_FindRing(&level, wx, wy, kPickRadius);
		if (w.drag_object >= 0 && w.drag_ring >= 0) {
			if (objects)
				w.drag_ring = -1;
			else
				w.drag_object = -1;
		}
		w.moved = false;
		if (w.drag_object >= 0) {
			w.drag_dx = level.objects[w.drag_object].x - wx;
			w.drag_dy = level.objects[w.drag_object].y - wy;
			w.objects->selectRow(w.drag_object);
		} else if (w.drag_ring >= 0) {
			w.drag_dx = level.rings[w.drag_ring].x - wx;
			w.drag_dy = level.rings[w.drag_ring].y - wy;
			w.rings->selectRow(w.drag_ring);
		} else if (objects) {
			const EditorObject o = NewObject(wx, wy);
			const int at = EditorLevel_AddObject(&level, &o);
			Changed(at < 0 ? "The object list is full." : QString("Placed object $%1 at $%2, $%3.").arg(HexText(o.id, 2), HexText(o.x, 4), HexText(o.y, 3)));
			if (at >= 0)
				w.objects->selectRow(at);
		} else {
			EditorRing r = {};
			r.x = (uint16_t)qMax(0, wx);
			r.y = (uint16_t)qBound(0, wy, 0xFFF);
			r.count = (uint8_t)w.ring_count->value();
			r.vertical = w.vertical->isChecked();
			const int at = EditorLevel_AddRing(&level, &r);
			Changed(at < 0 ? "The ring list is full." : QString("Placed %1 rings at $%2, $%3.").arg(r.count).arg(HexText(r.x, 4), HexText(r.y, 3)));
		}
		return true;
	}
	if (kind == 1 && (w.drag_object >= 0 || w.drag_ring >= 0)) {
		if (w.drag_object >= 0) {
			EditorObject o = level.objects[w.drag_object];
			o.x = (uint16_t)qMax(0, wx + w.drag_dx);
			o.y = (uint16_t)qBound(0, wy + w.drag_dy, 0xFFF);
			w.drag_object = EditorLevel_SetObject(&level, w.drag_object, &o);
		} else {
			EditorRing r = level.rings[w.drag_ring];
			r.x = (uint16_t)qMax(0, wx + w.drag_dx);
			r.y = (uint16_t)qBound(0, wy + w.drag_dy, 0xFFF);
			w.drag_ring = EditorLevel_SetRing(&level, w.drag_ring, &r);
		}
		w.moved = true;
		return true;
	}
	if (kind == 2 && button == Qt::LeftButton && (w.drag_object >= 0 || w.drag_ring >= 0)) {
		const bool moved = w.moved;
		w.drag_object = w.drag_ring = -1;
		if (moved)
			Changed("Moved.");
		return true;
	}
	if (kind == 0 && button == Qt::RightButton) {
		const int found = objects ? EditorLevel_FindObject(&level, wx, wy, kPickRadius) : EditorLevel_FindRing(&level, wx, wy, kPickRadius);
		if (found >= 0) {
			objects ? EditorLevel_RemoveObject(&level, found) : EditorLevel_RemoveRing(&level, found);
			Changed("Deleted.");
		}
		return true;
	}
	return false;
}

void DrawOverlay(QPainter *p, const QRectF &dest, double scale) {
	if (!Editing())
		return;
	EditorPeek peek;
	Peek_EditorState(&peek);
	const EditorLevel &level = editor_session.level;
	auto to_widget = [&](int x, int y) { return QPointF(dest.left() + (x - peek.camera_x) * scale, dest.top() + (y - peek.camera_y) * scale); };
	const double half = 6 * scale;
	const int selected = w.objects->currentRow();
	QFont font = p->font();
	font.setPixelSize(qMax(8, int(8 * scale)));
	p->setFont(font);
	for (int i = 0; i < level.object_count; i++) {
		const EditorObject &o = level.objects[i];
		const QPointF at = to_widget(o.x, o.y);
		if (!dest.adjusted(-20, -20, 20, 20).contains(at))
			continue;
		p->setPen(QPen(i == selected ? QColor(255, 160, 0) : QColor(0, 255, 255), 1));
		p->setBrush(Qt::NoBrush);
		p->drawRect(QRectF(at.x() - half, at.y() - half, half * 2, half * 2));
		p->drawText(QPointF(at.x() - half, at.y() - half - 2), HexText(o.id, 2));
	}
	// The cursor: a ring when the rings are what is being placed, else a cross, where the camera is looking
	int cx, cy;
	Editor_GetCursor(&cx, &cy);
	const QPointF cursor = to_widget(cx, cy);
	p->setBrush(Qt::NoBrush);
	{ // (the thing itself is drawn by the game at the cursor; this marks the exact spot with a small cross, and an arrow for each flip)
		const QPointF at = cursor;
		p->setPen(QPen(QColor(255, 255, 80), 1));
		p->drawLine(QPointF(at.x() - half * 0.7, at.y()), QPointF(at.x() + half * 0.7, at.y()));
		p->drawLine(QPointF(at.x(), at.y() - half * 0.7), QPointF(at.x(), at.y() + half * 0.7));
		if (!w.place_rings->isChecked()) {
			if (w.x_flip->isChecked())
				p->drawText(QPointF(at.x() - half * 2.2, at.y() + 4), "<");
			if (w.y_flip->isChecked())
				p->drawText(QPointF(at.x() - 3, at.y() + half * 2.4), "v");
		}
	}
	{ // (what C would place: its id, name and subtype, beside the cursor)
		const QString what = w.place_rings->isChecked() ? QString("%1 rings").arg(w.ring_count->value())
		                                                : QString("$%1 %2  %3").arg(HexText(PickedId(), 2), ObjectLabel(PickedId()), SubtypeText(PickedId(), w.subtype->value()));
		p->setPen(QColor(255, 255, 80));
		p->drawText(QPointF(cursor.x() + half * 1.8, cursor.y() - half * 1.2), what);
	}
	p->setPen(QPen(QColor(255, 220, 0), 1));
	for (int i = 0; i < level.ring_count; i++) {
		const EditorRing &r = level.rings[i];
		for (int n = 0; n < r.count; n++) {
			const QPointF at = to_widget(r.vertical ? r.x : r.x + n * 0x18, r.vertical ? r.y + n * 0x18 : r.y);
			if (dest.adjusted(-20, -20, 20, 20).contains(at))
				p->drawEllipse(at, half * 0.8, half * 0.8);
		}
	}

	// The editor's own HUD, in place of the game's: where it is looking, the pointer, what there is and what a click will place
	QStringList lines;
	lines << QString("EDIT  %1%2").arg(LevelTitle(peek), level.dirty ? "   * unsaved" : "");
	lines << QString("Cursor  X %1  Y %2").arg(HexText(cx, 4), HexText(cy, 3));
	lines << QString("Camera  X %1  Y %2").arg(HexText(peek.camera_x, 4), HexText(peek.camera_y, 3));
	if (w.pointer_x >= 0)
		lines << QString("Pointer X %1  Y %2").arg(HexText(peek.camera_x + w.pointer_x, 4), HexText(peek.camera_y + w.pointer_y, 3));
	lines << QString("Objects %1  Rings %2  Remembered %3/255").arg(level.object_count).arg(level.ring_count).arg(EditorLevel_RememberCount(&level));
	if (w.tabs->currentIndex() == 0 && selected >= 0 && selected < level.object_count) {
		const EditorObject &o = level.objects[selected];
		lines << QString("Selected #%1  $%2 %3  %4").arg(selected).arg(HexText(o.id, 2), ObjectLabel(o.id), SubtypeText(o.id, o.subtype));
	} else if (w.tabs->currentIndex() == 1 && w.rings->currentRow() >= 0 && w.rings->currentRow() < level.ring_count) {
		const EditorRing &r = level.rings[w.rings->currentRow()];
		lines << QString("Selected #%1  %2 rings %3").arg(w.rings->currentRow()).arg(r.count).arg(r.vertical ? "down" : "across");
	}
	if (w.place_rings->isChecked())
		lines << QString("Click places %1 rings %2").arg(w.ring_count->value()).arg(w.vertical->isChecked() ? "down" : "across");
	else
		lines << QString("Click places $%1 %2  %3").arg(HexText(PickedId(), 2), ObjectLabel(PickedId()), SubtypeText(PickedId(), w.subtype->value()));
	lines << QString("Pad  A place  B erase  X/Y object  RS subtype (rings: count, across/down)  LT y-flip  RT x-flip  Select objects/rings");
	QFont mono("monospace");
	mono.setStyleHint(QFont::Monospace);
	mono.setPixelSize(qMax(10, int(6 * scale)));
	p->setFont(mono);
	const QFontMetrics fm(mono);
	int width = 0;
	for (const QString &line : lines)
		width = qMax(width, fm.horizontalAdvance(line));
	const QRectF panel(dest.left() + 4, dest.top() + 4, width + 12, fm.lineSpacing() * lines.size() + 8);
	p->setPen(Qt::NoPen);
	p->setBrush(QColor(0, 0, 0, 175));
	p->drawRect(panel);
	p->setPen(QColor(255, 255, 255));
	for (int i = 0; i < lines.size(); i++) {
		if (i == 0 && level.dirty)
			p->setPen(QColor(255, 190, 80));
		p->drawText(QPointF(panel.left() + 6, panel.top() + 4 + fm.ascent() + i * fm.lineSpacing()), lines[i]);
		p->setPen(QColor(255, 255, 255));
	}
}

// Object placement mode on the pad (EditorLive.h: C places, A and Y step through the list, the right stick the subtype, B deletes): what debug mode does, with the editor's full list of objects instead of the zone's debug list
void PadActions() {
	const uint16_t actions = Editor_TakePadActions();
	if (actions == 0 || !Editing())
		return;
	if (actions & EDITOR_PAD_TOGGLE) { // (Select: the other kind of thing; the tab says what the clicks place, and moves with it)
		w.tabs->setCurrentIndex(w.place_objects->isChecked() ? 1 : 0);
		SetMessage(w.place_rings->isChecked() ? "Placing rings." : "Placing objects.");
		return;
	}
	EditorLevel &level = editor_session.level;
	const bool objects = w.place_objects->isChecked();
	int cx, cy;
	Editor_GetCursor(&cx, &cy);
	if (actions & (EDITOR_PAD_NEXT | EDITOR_PAD_PREVIOUS)) { // (the next object that the filter shows, round the list)
		const int dir = (actions & EDITOR_PAD_PREVIOUS) ? -1 : 1, count = w.id_list->count();
		int row = w.id_list->currentRow();
		for (int n = 0; n < count; n++) {
			row = (row + dir + count) % count;
			if (!w.id_list->item(row)->isHidden()) {
				w.id_list->setCurrentRow(row);
				break;
			}
		}
	}
	if (actions & (EDITOR_PAD_VFLIP | EDITOR_PAD_HFLIP) && objects) { // (the flips the chosen object takes: the left trigger turns it upside down, the right one to face the other way)
		bool x_ok = false, y_ok = false;
		Editor_GhostFlips(&x_ok, &y_ok);
		if ((actions & EDITOR_PAD_VFLIP) && y_ok)
			w.y_flip->setChecked(!w.y_flip->isChecked());
		if ((actions & EDITOR_PAD_HFLIP) && x_ok)
			w.x_flip->setChecked(!w.x_flip->isChecked());
	}
	if (!objects) { // (ring mode: the right stick's sides change how many rings there are, its up and down whether they go across or down)
		if (actions & (EDITOR_PAD_SUBTYPE_DEC | EDITOR_PAD_SUBTYPE_INC))
			w.ring_count->setValue(w.ring_count->value() + ((actions & EDITOR_PAD_SUBTYPE_INC) ? 1 : 0) - ((actions & EDITOR_PAD_SUBTYPE_DEC) ? 1 : 0));
		if (actions & EDITOR_PAD_ALIGN)
			w.vertical->setChecked(!w.vertical->isChecked());
	}
	if (objects && (actions & (EDITOR_PAD_SUBTYPE_DEC | EDITOR_PAD_SUBTYPE_INC)))
		w.subtype->setValue((w.subtype->value() + ((actions & EDITOR_PAD_SUBTYPE_INC) ? 1 : 0) - ((actions & EDITOR_PAD_SUBTYPE_DEC) ? 1 : 0)) & 0xFF);
	if (actions & EDITOR_PAD_PLACE) {
		if (objects) {
			const EditorObject o = NewObject(cx, cy);
			const int at = EditorLevel_AddObject(&level, &o);
			Changed(at < 0 ? "The object list is full." : QString("Placed object $%1 at $%2, $%3.").arg(HexText(o.id, 2), HexText(o.x, 4), HexText(o.y, 3)));
			if (at >= 0)
				w.objects->selectRow(at);
		} else {
			EditorRing r = {};
			r.x = (uint16_t)qMax(0, cx);
			r.y = (uint16_t)qBound(0, cy, 0xFFF);
			r.count = (uint8_t)w.ring_count->value();
			r.vertical = w.vertical->isChecked();
			const int at = EditorLevel_AddRing(&level, &r);
			Changed(at < 0 ? "The ring list is full." : QString("Placed %1 rings at $%2, $%3.").arg(r.count).arg(HexText(r.x, 4), HexText(r.y, 3)));
		}
	}
	if (actions & EDITOR_PAD_DELETE) {
		const int found = objects ? EditorLevel_FindObject(&level, cx, cy, kUnderCursor) : EditorLevel_FindRing(&level, cx, cy, kUnderCursor);
		if (found >= 0) {
			objects ? EditorLevel_RemoveObject(&level, found) : EditorLevel_RemoveRing(&level, found);
			Changed("Deleted.");
		}
	}
}

void Poll() {
	if (!IsOpen())
		return;
	EditorPeek peek;
	Peek_EditorState(&peek);
	// The editing goes on until it is stopped: another level (or none) only pauses it, and it takes the level up again when its own level runs
	const bool was_present = editor_present;
	editor_present = editor_open && peek.in_level && peek.zone == editor_session.zone && peek.act == editor_session.act;
	if (was_present && !editor_present && editor_open)
		Editor_Left(); // (another level: the playtest's checkpoints must not follow it)
	if (peek.in_level != w.shown_in_level || peek.zone != w.shown_zone || peek.act != w.shown_act || w.edit_button->text().isEmpty()) {
		w.shown_in_level = peek.in_level;
		w.shown_zone = peek.zone;
		w.shown_act = peek.act;
		w.level_label->setText(peek.in_level ? "Level: " + LevelTitle(peek) : "No level is running.");
	}
	const QString button = editor_open ? "Editing: on" : "Editing: off";
	if (w.edit_button->text() != button)
		w.edit_button->setText(button);
	if (w.edit_button->isChecked() != editor_open) // (the switch shows whether the editor has the level)
		w.edit_button->setChecked(editor_open);
	w.edit_button->setEnabled(editor_open || peek.in_level);
	w.playtest_button->setEnabled(editor_present);
	if (!editor_present && w.playtest_button->isChecked()) { // (the editing ended or paused: the playtest with it)
		w.playtest_button->blockSignals(true);
		w.playtest_button->setChecked(false);
		w.playtest_button->blockSignals(false);
	}
	w.playtest_button->setText(editor_playtest ? "Back to editing" : "Playtest (show Sonic)");
	if (Editing()) // (the cursor the pad moves is drawn by the game as what C would place: the object as it looks, or the rings)
		Editor_SetGhost(w.drag_object < 0 && w.drag_ring < 0, w.place_rings->isChecked(), PickedId(), w.subtype->value(), w.x_flip->isChecked(), w.y_flip->isChecked(), w.ring_count->value(), w.vertical->isChecked());
	else
		Editor_SetGhost(false, false, 0, 0, false, false, 0, false);
	PadActions();
}

} // namespace LevelEditor
